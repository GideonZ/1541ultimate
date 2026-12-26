--------------------------------------------------------------------------------
-- Gideon's Logic B.V. - Copyright 2026
--
-- Description: Simulation model of a JTAG TAP with user instructions.
--------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;

entity tap_model is
generic (
    g_ir_length : natural;
    g_idcode    : std_logic_vector(31 downto 0);
    g_ir_idcode : std_logic_vector );
port (
    tck, tms, tdi   : in  std_logic;
    tdo             : out std_logic := '1';
    ir              : out std_logic_vector(g_ir_length-1 downto 0);
    user_sel        : in  std_logic; -- a user instruction is loaded
    user_tdo        : in  std_logic;
    capture_dr      : out std_logic;
    shift_dr        : out std_logic;
    update_dr       : out std_logic );
end entity;

architecture model of tap_model is
    type t_tap is (reset, idle, select_dr, capture_dr_s, shift_dr_s, exit1_dr, pause_dr, exit2_dr, update_dr_s,
                   select_ir, capture_ir, shift_ir, exit1_ir, pause_ir, exit2_ir, update_ir);
    type t_next is array(t_tap, std_ulogic range '0' to '1') of t_tap;
    constant c_next : t_next := (
        reset        => (idle, reset),            idle         => (idle, select_dr),
        select_dr    => (capture_dr_s, select_ir),capture_dr_s => (shift_dr_s, exit1_dr),
        shift_dr_s   => (shift_dr_s, exit1_dr),   exit1_dr     => (pause_dr, update_dr_s),
        pause_dr     => (pause_dr, exit2_dr),     exit2_dr     => (shift_dr_s, update_dr_s),
        update_dr_s  => (idle, select_dr),        select_ir    => (capture_ir, reset),
        capture_ir   => (shift_ir, exit1_ir),     shift_ir     => (shift_ir, exit1_ir),
        exit1_ir     => (pause_ir, update_ir),    pause_ir     => (pause_ir, exit2_ir),
        exit2_ir     => (shift_ir, update_ir),    update_ir    => (idle, select_dr) );
    signal tap      : t_tap := reset;
    signal ir_i     : std_logic_vector(g_ir_length-1 downto 0) := g_ir_idcode;
    signal ir_sr    : std_logic_vector(g_ir_length-1 downto 0) := (others => '0');
    signal dr       : std_logic_vector(31 downto 0) := (others => '0');
begin
    ir         <= ir_i;
    capture_dr <= '1' when tap = capture_dr_s else '0';
    shift_dr   <= '1' when tap = shift_dr_s else '0';
    update_dr  <= '1' when tap = update_dr_s else '0';

    process(tck)
    begin
        if rising_edge(tck) then
            tap <= c_next(tap, to_x01(tms));
            case tap is
            when reset      => ir_i <= g_ir_idcode;
            when capture_ir => ir_sr <= (0 => '1', others => '0');
            when shift_ir   => ir_sr <= tdi & ir_sr(ir_sr'high downto 1);
            when capture_dr_s =>
                dr <= (others => '0'); -- bypass
                if ir_i = g_ir_idcode then
                    dr <= g_idcode;
                end if;
            when shift_dr_s =>
                if ir_i = g_ir_idcode then
                    dr <= tdi & dr(31 downto 1);
                else
                    dr(0) <= tdi;
                end if;
            when others => null;
            end case;
        end if;
        if falling_edge(tck) then
            if tap = update_ir then
                ir_i <= ir_sr;
            end if;
            tdo <= '1';
            if tap = shift_ir then
                tdo <= ir_sr(0);
            elsif tap = shift_dr_s and user_sel = '1' then
                tdo <= user_tdo;
            elsif tap = shift_dr_s then
                tdo <= dr(0);
            end if;
        end if;
    end process;
end architecture;
