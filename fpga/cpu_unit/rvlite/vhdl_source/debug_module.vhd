--------------------------------------------------------------------------------
-- Gideon's Logic B.V. - Copyright 2026
--
-- Description: Debug Module for one core, according to the RiscV debug
--              specification 0.13.2. It is accessed through the Debug Module
--              Interface (see jtag_dtm), and gives instructions to the core
--              when that is in debug mode (see core_debug).
--
--  * Abstract command 'access register' for x0-x31, 32 bits. A transfer is one
--    instruction that copies between the register and 'data0', which the core
--    sees as CSR 0x7B4. It sets cmderr = 2 for all other commands and registers;
--    debuggers then use the program buffer.
--  * Program buffer of 2 words, followed by an implicit EBREAK. The debugger
--    reads and writes memory and CSRs with it. The instructions are given to
--    the core one by one, so jumps are not possible; they are exceptions.
--  * abstractauto is supported, to read and write blocks of memory with one
--    DMI access per word.
--  * ndmreset resets the core, but not its peripherals.
--  * No system bus access: memory can only be accessed when the core is halted.
--
--  This block has no reset: it keeps its state, such as 'reset halt request',
--  when the core is reset. It is initialized by configuration and by dmactive.
--------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

use work.core_pkg.all;

entity debug_module is
port (
    clock       : in  std_logic;

    dmi_req     : in  t_dmi_req;
    dmi_resp    : out t_dmi_resp := (ack => '0', data => (others => '0'));

    hart_reset  : in  std_logic; -- the core is in reset
    ndmreset    : out std_logic;

    dbg_req     : out t_debug_req;
    dbg_resp    : in  t_debug_resp
);
end entity;

architecture arch of debug_module is
    constant c_data0        : std_logic_vector(6 downto 0) := "0000100"; -- 04
    constant c_dmcontrol    : std_logic_vector(6 downto 0) := "0010000"; -- 10
    constant c_dmstatus     : std_logic_vector(6 downto 0) := "0010001"; -- 11
    constant c_hartinfo     : std_logic_vector(6 downto 0) := "0010010"; -- 12
    constant c_abstractcs   : std_logic_vector(6 downto 0) := "0010110"; -- 16
    constant c_command      : std_logic_vector(6 downto 0) := "0010111"; -- 17
    constant c_abstractauto : std_logic_vector(6 downto 0) := "0011000"; -- 18
    constant c_progbuf0     : std_logic_vector(6 downto 0) := "0100000"; -- 20
    constant c_progbuf1     : std_logic_vector(6 downto 0) := "0100001"; -- 21
    constant c_haltsum0     : std_logic_vector(6 downto 0) := "1000000"; -- 40

    constant c_err_busy         : std_logic_vector(2 downto 0) := "001";
    constant c_err_unsupported  : std_logic_vector(2 downto 0) := "010";
    constant c_err_exception    : std_logic_vector(2 downto 0) := "011";
    constant c_err_haltresume   : std_logic_vector(2 downto 0) := "100";

    constant c_inst_ebreak  : std_logic_vector(31 downto 0) := X"00100073";
    constant c_inst_mret    : std_logic_vector(31 downto 0) := X"30200073";

    type t_words is array(natural range <>) of std_logic_vector(31 downto 0);

    -- check:    decode the abstract command
    -- progbuf:  next instruction of the program buffer
    -- send:     wait until the core accepts the instruction
    -- complete: wait until the core has executed the instruction
    -- leave:    wait until the core has left debug mode
    type t_state is (idle, check, progbuf, send, complete, leave);
    signal state        : t_state := idle;
    signal busy         : std_logic;

    signal dmactive     : std_logic := '0';
    signal ndmreset_i   : std_logic := '0';
    signal haltreq      : std_logic := '0';
    signal resethaltreq : std_logic := '0';
    signal resumereq    : std_logic := '0'; -- pending
    signal resumeack    : std_logic := '0';
    signal havereset    : std_logic := '1';
    signal cmderr       : std_logic_vector(2 downto 0) := "000";
    signal command      : std_logic_vector(31 downto 0) := (others => '0');
    signal auto_data    : std_logic := '0';
    signal auto_progbuf : std_logic_vector(1 downto 0) := "00";
    signal data0        : std_logic_vector(31 downto 0) := (others => '0');
    signal progbufs     : t_words(0 to 1) := (others => (others => '0'));
    signal pb_index     : integer range 0 to 2 := 0;

    signal inst_valid   : std_logic := '0';
    signal instruction  : std_logic_vector(31 downto 0) := (others => '0');
    signal resume       : std_logic := '0';

    alias cmd_type      : std_logic_vector(7 downto 0) is command(31 downto 24);
    alias cmd_size      : std_logic_vector(2 downto 0) is command(22 downto 20);
    alias cmd_postinc   : std_logic is command(19);
    alias cmd_postexec  : std_logic is command(18);
    alias cmd_transfer  : std_logic is command(17);
    alias cmd_write     : std_logic is command(16);
    alias cmd_regno     : std_logic_vector(15 downto 0) is command(15 downto 0);
begin
    busy     <= '0' when state = idle or resume = '1' else '1';
    ndmreset <= ndmreset_i;

    dbg_req.halt        <= haltreq;
    dbg_req.reset_halt  <= resethaltreq;
    dbg_req.inst_valid  <= inst_valid;
    dbg_req.instruction <= instruction;
    dbg_req.resume      <= resume;
    dbg_req.data        <= data0;

    process(clock)
        variable v_exec     : boolean; -- start the abstract command
        variable v_protect  : boolean; -- not allowed while a command is executed
        variable v_rdata    : std_logic_vector(31 downto 0);
    begin
        if rising_edge(clock) then
            --------------------------------------------------------------------
            -- Execution of commands
            --------------------------------------------------------------------
            case state is
            when idle =>
                pb_index <= 0;
                if resumereq = '1' then
                    resumereq <= '0';
                    if dbg_resp.halted = '1' then
                        instruction <= c_inst_mret;
                        inst_valid  <= '1';
                        resume      <= '1';
                        state       <= send;
                    else
                        resumeack   <= '1';
                    end if;
                end if;

            when check =>
                if cmd_type /= X"00" or cmd_postinc = '1' or (cmd_transfer = '1' and
                        (cmd_size /= "010" or cmd_regno(15 downto 5) /= "00010000000")) then
                    cmderr <= c_err_unsupported;
                    state  <= idle;
                elsif dbg_resp.halted = '0' then
                    cmderr <= c_err_haltresume;
                    state  <= idle;
                elsif cmd_transfer = '1' then
                    if cmd_write = '1' then -- csrr  xN, data0
                        instruction <= c_csr_data0 & "00000" & "010" & cmd_regno(4 downto 0) & "1110011";
                    else                    -- csrw  data0, xN
                        instruction <= c_csr_data0 & cmd_regno(4 downto 0) & "001" & "00000" & "1110011";
                    end if;
                    inst_valid <= '1';
                    state      <= send;
                else
                    state <= progbuf;
                end if;

            when progbuf =>
                if cmd_postexec = '0' or pb_index = 2 then
                    state <= idle;
                elsif progbufs(pb_index) = c_inst_ebreak then
                    state <= idle;
                else
                    instruction <= progbufs(pb_index);
                    inst_valid  <= '1';
                    pb_index    <= pb_index + 1;
                    state       <= send;
                end if;

            when send =>
                if dbg_resp.inst_ready = '1' then
                    inst_valid <= '0';
                    if resume = '1' then
                        state <= leave;
                    else
                        state <= complete;
                    end if;
                end if;

            when complete =>
                if dbg_resp.busy = '0' then
                    if dbg_resp.exception = '1' then
                        cmderr <= c_err_exception;
                        state  <= idle;
                    else
                        state  <= progbuf;
                    end if;
                end if;

            when leave =>
                if dbg_resp.halted = '0' then
                    resume    <= '0';
                    resumeack <= '1';
                    state     <= idle;
                end if;
            end case;

            if dbg_resp.data_write = '1' then
                data0 <= dbg_resp.data;
            end if;

            -- Reset of the core ends any command
            if hart_reset = '1' then
                havereset  <= '1';
                inst_valid <= '0';
                resume     <= '0';
                if state /= idle then
                    state  <= idle;
                    if resume = '0' then
                        cmderr <= c_err_haltresume;
                    end if;
                end if;
            end if;

            --------------------------------------------------------------------
            -- Registers
            --------------------------------------------------------------------
            v_exec    := false;
            v_protect := false;
            v_rdata   := (others => '0');

            case dmi_req.address is
            when c_data0 =>
                v_rdata   := data0;
                v_exec    := auto_data = '1';
                v_protect := true;

            when c_progbuf0 =>
                v_rdata   := progbufs(0);
                v_exec    := auto_progbuf(0) = '1';
                v_protect := true;

            when c_progbuf1 =>
                v_rdata   := progbufs(1);
                v_exec    := auto_progbuf(1) = '1';
                v_protect := true;

            when c_dmcontrol =>
                v_rdata(1) := ndmreset_i;
                v_rdata(0) := dmactive;

            when c_dmstatus =>
                v_rdata(22) := '1'; -- impebreak
                v_rdata(19 downto 18) := havereset & havereset;
                v_rdata(17 downto 16) := resumeack & resumeack;
                v_rdata(11 downto 10) := not dbg_resp.halted & not dbg_resp.halted;
                v_rdata(9 downto 8)   := dbg_resp.halted & dbg_resp.halted;
                v_rdata(7) := '1'; -- authenticated
                v_rdata(5) := '1'; -- hasresethaltreq
                v_rdata(3 downto 0) := X"2"; -- version 0.13

            when c_hartinfo =>
                v_rdata(15 downto 12) := X"1"; -- one data register, as a CSR
                v_rdata(11 downto 0)  := c_csr_data0;

            when c_abstractcs =>
                v_rdata(28 downto 24) := "00010"; -- progbufsize
                v_rdata(12)           := busy;
                v_rdata(10 downto 8)  := cmderr;
                v_rdata(3 downto 0)   := X"1"; -- datacount
                v_protect := dmi_req.write = '1';

            when c_command =>
                v_exec    := dmi_req.write = '1';
                v_protect := dmi_req.write = '1';

            when c_abstractauto =>
                v_rdata(17 downto 16) := auto_progbuf;
                v_rdata(0)            := auto_data;
                v_protect := dmi_req.write = '1';

            when c_haltsum0 =>
                v_rdata(0) := dbg_resp.halted;

            when others =>
                null;
            end case;

            dmi_resp.ack <= dmi_req.request;
            if dmi_req.request = '1' then
                dmi_resp.data <= v_rdata;

                if v_protect and busy = '1' then
                    if cmderr = "000" then
                        cmderr <= c_err_busy;
                    end if;
                else
                    if dmi_req.write = '1' then
                        case dmi_req.address is
                        when c_data0 =>
                            data0 <= dmi_req.data;
                        when c_progbuf0 =>
                            progbufs(0) <= dmi_req.data;
                        when c_progbuf1 =>
                            progbufs(1) <= dmi_req.data;
                        when c_dmcontrol =>
                            dmactive   <= dmi_req.data(0);
                            ndmreset_i <= dmi_req.data(1);
                            haltreq    <= dmi_req.data(31);
                            if dmi_req.data(31) = '0' and dmi_req.data(30) = '1' then
                                resumereq <= '1';
                                resumeack <= '0';
                            end if;
                            if dmi_req.data(28) = '1' then
                                havereset <= '0';
                            end if;
                            if dmi_req.data(2) = '1' then
                                resethaltreq <= '0';
                            elsif dmi_req.data(3) = '1' then
                                resethaltreq <= '1';
                            end if;
                        when c_abstractcs =>
                            cmderr <= cmderr and not dmi_req.data(10 downto 8);
                        when c_command =>
                            if cmderr = "000" then
                                command <= dmi_req.data;
                            end if;
                        when c_abstractauto =>
                            auto_data    <= dmi_req.data(0);
                            auto_progbuf <= dmi_req.data(17 downto 16);
                        when others =>
                            null;
                        end case;
                    end if;
                    if v_exec and cmderr = "000" and hart_reset = '0' then
                        if state = idle and resumereq = '0' then
                            pb_index <= 0;
                            state    <= check;
                        else -- resuming
                            cmderr   <= c_err_haltresume;
                        end if;
                    end if;
                end if;
            end if;

            if dmactive = '0' then
                ndmreset_i   <= '0';
                haltreq      <= '0';
                resethaltreq <= '0';
                resumereq    <= '0';
                resumeack    <= '0';
                cmderr       <= "000";
                auto_data    <= '0';
                auto_progbuf <= "00";
            end if;
        end if;
    end process;
end architecture;
