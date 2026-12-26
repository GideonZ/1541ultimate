--------------------------------------------------------------------------------
-- Gideon's Logic B.V. - Copyright 2026
--
-- Description: Debug support in the core, according to the RiscV debug
--              specification 0.13.2: debug mode, single step, breakpoints and
--              watchpoints. The debugger controls it through 'debug_module'.
--
--  Entry
--  * 'take_o' accompanies an instruction in execute, and tells to enter debug
--    mode instead of executing it. The instruction has no effect, and dpc gets
--    its address. So the core always stops exactly between two instructions.
--    The entry flushes the pipeline like a jump does.
--  * EBREAK enters debug mode as well when dcsr.ebreakm is set.
--
--  Debug mode
--  * The fetch unit stands still. The debug module gives instructions to the
--    decode stage. They use the normal data path, including the data cache.
--    Jumps and traps do not take place, but are reported as exceptions. So are
--    accesses to CSRs that do not exist, because debuggers use that to find out
--    what the core supports. (Outside debug mode, these just read as zero.)
--  * MRET with 'resume' set leaves debug mode; its target is then dpc.
--  * Interrupts are masked, also during a single step (dcsr.stepie = 0).
--
--  Triggers
--  * Each trigger (mcontrol, type 2) matches one address exactly, for execute,
--    load and/or store, and always acts before the instruction.
--  * Triggers can only be set in debug mode (dmode and action are fixed at 1).
--  * The execute address is compared in the decode stage.
--  * The load/store address is known in execute, but a comparison in that same
--    cycle would be too slow. While a load/store trigger is set, 'hold_o' keeps
--    each load and store in decode for two extra cycles, as a data hazard does.
--------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

use work.core_pkg.all;

entity core_debug is
generic (
    g_triggers  : positive := 2
);
port (
    clock       : in  std_logic;
    reset       : in  std_logic;

    dbg_i       : in  t_debug_req;
    dbg_o       : out t_debug_resp;

    -- pipeline
    fetch_i     : in  t_fetch_out;
    dec_ready   : in  std_logic; -- decode accepts an instruction
    dec_busy    : in  std_logic; -- decode holds an instruction
    hazard      : in  std_logic; -- data hazard; register values are not valid
    flush       : in  std_logic;
    exec_i      : in  t_decode_out;
    mem_address : in  std_logic_vector(31 downto 0); -- of the load or store in execute
    exec_ready  : in  std_logic;
    wb_busy     : in  std_logic; -- writeback holds an instruction

    debug_mode  : out std_logic;
    no_irq      : out std_logic; -- mask interrupts
    no_trap     : out std_logic; -- trap or mret in execute is handled here, not by the CSRs
    no_jump     : out std_logic;
    take_o      : out std_logic;
    hold_o      : out std_logic;
    dpc_o       : out std_logic_vector(31 downto 0);

    -- CSRs
    csr_i       : in  t_csr_req;
    csr_wdata   : in  std_logic_vector(31 downto 0);
    csr_rdata   : out std_logic_vector(31 downto 0)
);
end entity;

architecture arch of core_debug is
    constant c_tselect      : std_logic_vector(11 downto 0) := X"7A0";
    constant c_tdata1       : std_logic_vector(11 downto 0) := X"7A1";
    constant c_tdata2       : std_logic_vector(11 downto 0) := X"7A2";
    constant c_tinfo        : std_logic_vector(11 downto 0) := X"7A4";
    constant c_dcsr         : std_logic_vector(11 downto 0) := X"7B0";
    constant c_dpc          : std_logic_vector(11 downto 0) := X"7B1";

    constant c_cause_ebreak : std_logic_vector(2 downto 0) := "001";
    constant c_cause_trigger: std_logic_vector(2 downto 0) := "010";
    constant c_cause_halt   : std_logic_vector(2 downto 0) := "011";
    constant c_cause_step   : std_logic_vector(2 downto 0) := "100";
    constant c_cause_reset  : std_logic_vector(2 downto 0) := "101";

    type t_trigger is record
        m       : std_logic;
        execute : std_logic;
        store   : std_logic;
        load    : std_logic;
        address : std_logic_vector(31 downto 0);
    end record;
    type t_triggers is array(natural range <>) of t_trigger;

    -- off:   no single step in progress
    -- first: the next instruction that enters decode is the one to execute
    -- stop:  enter debug mode at the next instruction
    type t_step is (off, first, stop);
    -- lookup of the address of a load or store
    type t_watch is (address, compare, done);

    signal mode_i       : std_logic := '0';
    signal step         : t_step := off;
    signal reset_halt   : std_logic := '0';
    signal exception    : std_logic := '0';

    signal dcsr_ebreakm : std_logic := '0';
    signal dcsr_step    : std_logic := '0';
    signal dcsr_cause   : std_logic_vector(2 downto 0) := "000";
    signal dpc          : std_logic_vector(31 downto 0) := (others => '0');

    signal triggers     : t_triggers(0 to g_triggers-1) := (others => (address => X"00000000", others => '0'));
    signal tselect      : integer range 0 to g_triggers-1 := 0;
    signal tdata1       : std_logic_vector(31 downto 0);
    signal tdata2       : std_logic_vector(31 downto 0);

    signal exec_match   : std_logic;
    signal take_r       : std_logic := '0';
    signal trigger_r    : std_logic := '0';

    signal watch        : t_watch := address;
    signal watch_ena    : std_logic := '0';
    signal watch_adr    : std_logic_vector(31 downto 0) := (others => '0');
    signal watch_match  : std_logic := '0';
    signal watch_hit    : std_logic;
    signal hold         : std_logic;

    signal take         : std_logic;
    signal valid        : std_logic; -- instruction in execute completes in this cycle
    signal is_ebreak    : std_logic;
    signal enter        : std_logic;
    signal csr_write    : std_logic;
    signal csr_exists   : std_logic;
begin
    debug_mode <= mode_i;
    dpc_o      <= dpc;
    no_irq     <= '1' when mode_i = '1' or step /= off else '0';
    no_jump    <= mode_i and not dbg_i.resume;

    ----------------------------------------------------------------------------
    -- Execute triggers and other reasons to stop, evaluated together with decode
    ----------------------------------------------------------------------------
    process(triggers, fetch_i)
    begin
        exec_match <= '0';
        for i in triggers'range loop
            if triggers(i).m = '1' and triggers(i).execute = '1' and
               triggers(i).address = fetch_i.program_counter then
                exec_match <= '1';
            end if;
        end loop;
    end process;

    process(clock)
    begin
        if rising_edge(clock) then
            if dec_ready = '1' then
                trigger_r <= exec_match and not mode_i;
                take_r    <= '0';
                if mode_i = '0' and
                    (exec_match = '1' or dbg_i.halt = '1' or reset_halt = '1' or step = stop) then
                    take_r <= '1';
                end if;
            end if;
        end if;
    end process;

    ----------------------------------------------------------------------------
    -- Load / store triggers
    ----------------------------------------------------------------------------
    hold      <= '1' when watch_ena = '1' and mode_i = '0' and watch /= done and dec_busy = '1' and
                          (exec_i.mem_read = '1' or exec_i.mem_write = '1') else '0';
    hold_o    <= hold;
    watch_hit <= '1' when watch = done and watch_match = '1' else '0';

    process(clock)
        variable v_ena  : std_logic;
    begin
        if rising_edge(clock) then
            v_ena := '0';
            for i in triggers'range loop
                v_ena := v_ena or (triggers(i).m and (triggers(i).load or triggers(i).store));
            end loop;
            watch_ena <= v_ena;

            case watch is
            when address =>
                watch_adr <= mem_address;
                if hold = '1' and hazard = '0' then
                    watch <= compare;
                end if;
            when compare =>
                watch_match <= '0';
                for i in triggers'range loop
                    if triggers(i).m = '1' and triggers(i).address = watch_adr and
                        ((triggers(i).load = '1' and exec_i.mem_read = '1') or
                         (triggers(i).store = '1' and exec_i.mem_write = '1')) then
                        watch_match <= '1';
                    end if;
                end loop;
                watch <= done;
            when done =>
                null;
            end case;

            if dec_ready = '1' or flush = '1' or reset = '1' then
                watch <= address;
            end if;
        end if;
    end process;

    ----------------------------------------------------------------------------
    -- Entry and exit of debug mode, in execute
    ----------------------------------------------------------------------------
    take      <= (take_r or watch_hit) and not mode_i;
    take_o    <= take;
    is_ebreak <= '1' when exec_i.flow_ctrl = FL_JUMP and exec_i.flow_target = TRGT_TRAP and
                          exec_i.cause = "00011" else '0';
    no_trap   <= mode_i or (is_ebreak and dcsr_ebreakm);
    valid     <= exec_i.valid and not flush and exec_ready;
    enter     <= valid and not mode_i and (take or (is_ebreak and dcsr_ebreakm));
    csr_write <= csr_i.enable and exec_ready when csr_i.oper /= CSR_NONE else '0';

    process(clock)
    begin
        if rising_edge(clock) then
            if step = first and dec_ready = '1' and fetch_i.inst_valid = '1' and flush = '0' then
                step <= stop;
            end if;

            if dbg_i.inst_valid = '1' and dec_ready = '1' then
                exception <= '0';
            end if;

            if csr_write = '1' and mode_i = '1' then
                case csr_i.address is
                when c_dcsr =>
                    dcsr_ebreakm <= csr_wdata(15);
                    dcsr_step    <= csr_wdata(2);
                when c_dpc =>
                    dpc <= csr_wdata(31 downto 2) & "00";
                when c_tselect =>
                    if unsigned(csr_wdata) < g_triggers then
                        tselect <= to_integer(unsigned(csr_wdata(7 downto 0)));
                    end if;
                when c_tdata1 =>
                    triggers(tselect).m       <= csr_wdata(6);
                    triggers(tselect).execute <= csr_wdata(2);
                    triggers(tselect).store   <= csr_wdata(1);
                    triggers(tselect).load    <= csr_wdata(0);
                when c_tdata2 =>
                    triggers(tselect).address <= csr_wdata;
                when others =>
                    null;
                end case;
            end if;

            if enter = '1' then
                mode_i     <= '1';
                step       <= off;
                reset_halt <= '0';
                dpc        <= exec_i.program_counter;
                if (take_r = '1' and trigger_r = '1') or watch_hit = '1' then
                    dcsr_cause <= c_cause_trigger;
                elsif take_r = '0' then
                    dcsr_cause <= c_cause_ebreak;
                elsif reset_halt = '1' then
                    dcsr_cause <= c_cause_reset;
                elsif dbg_i.halt = '1' then
                    dcsr_cause <= c_cause_halt;
                else
                    dcsr_cause <= c_cause_step;
                end if;
            elsif valid = '1' and mode_i = '1' then
                if dbg_i.resume = '1' then
                    mode_i <= '0';
                    if dcsr_step = '1' then
                        step <= first;
                    end if;
                elsif (exec_i.flow_ctrl /= FL_NEXT and exec_i.fence_i = '0') or
                      (exec_i.csr_access = '1' and csr_exists = '0') then
                    exception <= '1';
                end if;
            end if;

            if reset = '1' then
                mode_i       <= '0';
                step         <= off;
                reset_halt   <= dbg_i.reset_halt;
                exception    <= '0';
                dcsr_ebreakm <= '0';
                dcsr_step    <= '0';
                dcsr_cause   <= "000";
                tselect      <= 0;
                for i in triggers'range loop
                    triggers(i).m <= '0';
                end loop;
            end if;
        end if;
    end process;

    with csr_i.address select csr_exists <=
        '1' when X"015" | X"300" | X"301" | X"304" | X"305" | X"340" | X"341" | X"342" | X"343" | X"344",
        '1' when c_tselect | c_tdata1 | c_tdata2 | c_tinfo | c_dcsr | c_dpc | c_csr_data0,
        '1' when X"7C0" | X"F11" | X"F12" | X"F13" | X"F14" | X"F15",
        '0' when others;

    ----------------------------------------------------------------------------
    -- CSR read data
    ----------------------------------------------------------------------------
    process(triggers, tselect)
    begin
        tdata1 <= X"28001000"; -- type 2 (address match), dmode, action: enter debug mode
        tdata1(6) <= triggers(tselect).m;
        tdata1(2) <= triggers(tselect).execute;
        tdata1(1) <= triggers(tselect).store;
        tdata1(0) <= triggers(tselect).load;
        tdata2    <= triggers(tselect).address;
    end process;

    process(csr_i, mode_i, dbg_i, dcsr_ebreakm, dcsr_step, dcsr_cause, dpc, tselect, tdata1, tdata2)
    begin
        csr_rdata <= (others => '0');
        case csr_i.address is
        when c_tselect =>
            csr_rdata <= std_logic_vector(to_unsigned(tselect, 32));
        when c_tdata1 =>
            csr_rdata <= tdata1;
        when c_tdata2 =>
            csr_rdata <= tdata2;
        when c_tinfo =>
            csr_rdata <= X"00000004"; -- type 2 is supported
        when c_dcsr =>
            if mode_i = '1' then
                csr_rdata(31 downto 28) <= X"4"; -- debug specification 0.13
                csr_rdata(15)           <= dcsr_ebreakm;
                csr_rdata(8 downto 6)   <= dcsr_cause;
                csr_rdata(2)            <= dcsr_step;
                csr_rdata(1 downto 0)   <= "11"; -- machine mode
            end if;
        when c_dpc =>
            if mode_i = '1' then
                csr_rdata <= dpc;
            end if;
        when c_csr_data0 =>
            if mode_i = '1' then
                csr_rdata <= dbg_i.data;
            end if;
        when others =>
            null;
        end case;
    end process;

    ----------------------------------------------------------------------------
    -- To the debug module
    ----------------------------------------------------------------------------
    dbg_o.halted     <= mode_i;
    dbg_o.inst_ready <= dec_ready and mode_i;
    dbg_o.busy       <= dec_busy or wb_busy or not exec_ready;
    dbg_o.exception  <= exception;
    dbg_o.data_write <= csr_write and mode_i when csr_i.address = c_csr_data0 else '0';
    dbg_o.data       <= csr_wdata;
end architecture;
