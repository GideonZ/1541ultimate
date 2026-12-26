--------------------------------------------------------------------------------
-- Gideon's Logic B.V. - Copyright 2026
--
-- Description: JTAG Debug Transport Module for RiscV, according to the debug
--              specification 0.13.2. It implements the data registers 'dtmcs'
--              (32 bits) and 'dmi' (41 bits), and passes the accesses to the
--              debug module in the clock domain of the CPU.
--
--  The JTAG TAP itself is the one of the FPGA. It is connected by one of the
--  blocks jtag_tap_xilinx, jtag_tap_lattice and jtag_tap_altera, that give
--  each of the two registers its own JTAG instruction. The debugger only needs
--  to know the instruction codes.
--
--  TAP side
--  * sel_dtmcs / sel_dmi tell which instruction is loaded.
--  * capture, shift and update are high in the TAP states Capture-DR, Shift-DR
--    and Update-DR; they are used at the rising edge of tck that ends the state.
--  * shift and either sel may only be high together for the registers of this
--    block. An update is only done after a shift, so capture and update may
--    also occur for other JTAG instructions.
--  * With g_late_tdi, tdi comes one tck later than the shift that it belongs
--    to, as on the ECP5.
--
--  Clock crossing
--  * A request toggles req_toggle, and its answer toggles ack_toggle. The
--    registers *_tig_src are stable while the other side copies them to
--    *_tig_dst; the constraint files have false paths for these names.
--------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

use work.core_pkg.all;

entity jtag_dtm is
generic (
    g_late_tdi  : boolean := false;
    g_idle      : natural := 5  -- hint for the debugger: tck cycles in Run-Test/Idle per access (max 7)
);
port (
    tck         : in  std_logic;
    sel_dtmcs   : in  std_logic;
    sel_dmi     : in  std_logic;
    capture     : in  std_logic;
    shift       : in  std_logic;
    update      : in  std_logic;
    tdi         : in  std_logic;
    tdo         : out std_logic;

    clock       : in  std_logic;
    dmi_req     : out t_dmi_req := c_dmi_req_init;
    dmi_resp    : in  t_dmi_resp
);
end entity;

architecture arch of jtag_dtm is
    constant c_version      : std_logic_vector(3 downto 0) := X"1"; -- debug specification 0.13
    constant c_abits        : std_logic_vector(5 downto 0) := "000111";

    constant c_op_nop       : std_logic_vector(1 downto 0) := "00";
    constant c_op_reserved  : std_logic_vector(1 downto 0) := "11";
    constant c_stat_ok      : std_logic_vector(1 downto 0) := "00";
    constant c_stat_busy    : std_logic_vector(1 downto 0) := "11";

    -- tck domain
    signal sr               : std_logic_vector(40 downto 0) := (others => '0');
    signal shift_ena        : std_logic;
    signal shift_dmi        : std_logic;
    signal late_ena         : std_logic := '0';
    signal late_dmi         : std_logic := '0';
    signal shifted_dtmcs    : std_logic := '0';
    signal shifted_dmi      : std_logic := '0';
    signal dmistat          : std_logic_vector(1 downto 0) := c_stat_ok;
    signal busy             : std_logic;
    signal req_toggle       : std_logic := '0';
    signal ack_toggle_c     : std_logic;
    signal req_tig_src      : std_logic_vector(39 downto 0) := (others => '0'); -- write, address, data
    signal data_tig_dst     : std_logic_vector(31 downto 0) := (others => '0');

    -- clock domain
    signal req_toggle_c     : std_logic;
    signal req_toggle_d     : std_logic := '0';
    signal request          : std_logic := '0';
    signal req_tig_dst      : std_logic_vector(39 downto 0) := (others => '0');
    signal ack_toggle       : std_logic := '0';
    signal data_tig_src     : std_logic_vector(31 downto 0) := (others => '0');
begin
    assert g_idle < 8
        report "jtag_dtm: g_idle must fit in 3 bits" severity failure;

    ----------------------------------------------------------------------------
    -- JTAG side
    ----------------------------------------------------------------------------
    process(tck)
    begin
        if rising_edge(tck) then
            late_ena <= shift and (sel_dtmcs or sel_dmi);
            late_dmi <= sel_dmi;
        end if;
    end process;

    shift_ena <= late_ena when g_late_tdi else shift and (sel_dtmcs or sel_dmi);
    shift_dmi <= late_dmi when g_late_tdi else sel_dmi;
    -- When the last shift still has to be done, the next bit to send is at position 1
    tdo       <= sr(1) when g_late_tdi and late_ena = '1' else sr(0);

    busy      <= req_toggle xor ack_toggle_c;

    process(tck)
    begin
        if rising_edge(tck) then
            if busy = '0' then
                data_tig_dst <= data_tig_src;
            end if;

            if shift_ena = '1' then
                sr <= '0' & sr(sr'high downto 1);
                if shift_dmi = '1' then
                    sr(40) <= tdi;
                    shifted_dmi <= '1';
                else
                    sr(31) <= tdi;
                    shifted_dtmcs <= '1';
                end if;

            elsif capture = '1' then
                shifted_dmi   <= '0';
                shifted_dtmcs <= '0';
                if sel_dmi = '1' then -- the address stays the one of the last access
                    sr <= req_tig_src(38 downto 32) & data_tig_dst & dmistat;
                    if busy = '1' then
                        sr(1 downto 0) <= c_stat_busy;
                        dmistat        <= c_stat_busy;
                    end if;
                elsif sel_dtmcs = '1' then
                    sr <= (others => '0');
                    sr(14 downto 12) <= std_logic_vector(to_unsigned(g_idle, 3));
                    sr(11 downto 10) <= dmistat;
                    sr(9 downto 4)   <= c_abits;
                    sr(3 downto 0)   <= c_version;
                end if;

            elsif update = '1' then
                shifted_dmi   <= '0';
                shifted_dtmcs <= '0';
                if shifted_dtmcs = '1' then
                    if sr(16) = '1' or sr(17) = '1' then -- dmireset, dmihardreset
                        dmistat <= c_stat_ok;
                    end if;
                elsif shifted_dmi = '1' and dmistat = c_stat_ok then
                    if sr(1 downto 0) /= c_op_nop and sr(1 downto 0) /= c_op_reserved then
                        if busy = '1' then
                            dmistat <= c_stat_busy;
                        else
                            req_tig_src(39) <= sr(1); -- op: 1 = read, 2 = write
                            req_tig_src(38 downto 0) <= sr(40 downto 2);
                            req_toggle <= not req_toggle;
                        end if;
                    end if;
                end if;
            end if;
        end if;
    end process;

    i_sync_ack: entity work.level_synchronizer
    port map (
        clock   => tck,
        input   => ack_toggle,
        input_c => ack_toggle_c
    );

    ----------------------------------------------------------------------------
    -- CPU side
    ----------------------------------------------------------------------------
    i_sync_req: entity work.level_synchronizer
    port map (
        clock   => clock,
        input   => req_toggle,
        input_c => req_toggle_c
    );

    process(clock)
    begin
        if rising_edge(clock) then
            req_toggle_d <= req_toggle_c;
            request      <= req_toggle_c xor req_toggle_d;
            if req_toggle_c /= req_toggle_d then
                req_tig_dst <= req_tig_src;
            end if;
            if dmi_resp.ack = '1' then
                data_tig_src <= dmi_resp.data;
                ack_toggle   <= not ack_toggle;
            end if;
        end if;
    end process;

    dmi_req.request <= request;
    dmi_req.write   <= req_tig_dst(39);
    dmi_req.address <= req_tig_dst(38 downto 32);
    dmi_req.data    <= req_tig_dst(31 downto 0);
end architecture;
