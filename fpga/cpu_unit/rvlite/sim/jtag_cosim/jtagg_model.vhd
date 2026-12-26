--------------------------------------------------------------------------------
-- Gideon's Logic B.V. - Copyright 2026
--
-- Description: Simulation model of the JTAG block of the Lattice ECP5, because there
--              is no vendor model for VHDL. JTDI is a register on the rising edge
--              of TCK. The FPGA pins are signals in package jtag_pins, because the
--              design does not connect them.
--------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;

package jtag_pins is
    signal pin_tck  : std_logic := '0';
    signal pin_tms  : std_logic := '1';
    signal pin_tdi  : std_logic := '0';
    signal pin_tdo  : std_logic; -- driven by JTAGG
end package;

library ieee;
use ieee.std_logic_1164.all;
use work.jtag_pins.all;

entity JTAGG is
generic (
    ER1   : string := "ENABLED";
    ER2   : string := "ENABLED" );
port (
    TCK, TMS, TDI, JTDO2, JTDO1 : in std_logic := 'X';
    TDO, JTDI, JTCK, JRTI2, JRTI1,
    JSHIFT, JUPDATE, JRSTN, JCE2, JCE1  : out std_logic := 'X' );
end entity;

architecture model of JTAGG is
    signal ir       : std_logic_vector(7 downto 0);
    signal er1_sel  : std_logic;
    signal er2_sel  : std_logic;
    signal user_sel : std_logic;
    signal user_tdo : std_logic;
    signal capture  : std_logic;
    signal shift    : std_logic;
begin
    i_tap: entity work.tap_model
    generic map (8, X"41111043", X"E0")
    port map (pin_tck, pin_tms, pin_tdi, pin_tdo, ir, user_sel, user_tdo, capture, shift, JUPDATE);

    er1_sel  <= '1' when ir = X"32" else '0';
    er2_sel  <= '1' when ir = X"38" else '0';
    user_sel <= er1_sel or er2_sel;
    user_tdo <= JTDO1 when er1_sel = '1' else JTDO2;
    JCE1     <= er1_sel and (capture or shift);
    JCE2     <= er2_sel and (capture or shift);
    JSHIFT   <= shift;
    JTCK     <= pin_tck;
    JTDI     <= pin_tdi when rising_edge(pin_tck);
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use work.jtag_pins.all;

entity jtagg_pins is -- connects the FPGA pins to JTAGG
port (
    tck, tms, tdi   : in  std_logic;
    tdo             : out std_logic );
end entity;

architecture model of jtagg_pins is
begin
    pin_tck <= tck;
    pin_tms <= tms;
    pin_tdi <= tdi;
    tdo     <= pin_tdo;
end architecture;

library ieee;
use ieee.std_logic_1164.all;

package components is
    component JTAGG
    generic (
        ER1   : string := "ENABLED";
        ER2   : string := "ENABLED" );
    port (
        TCK, TMS, TDI, JTDO2, JTDO1 : in std_logic := 'X';
        TDO, JTDI, JTCK, JRTI2, JRTI1,
        JSHIFT, JUPDATE, JRSTN, JCE2, JCE1  : out std_logic := 'X' );
    end component;
end package;
