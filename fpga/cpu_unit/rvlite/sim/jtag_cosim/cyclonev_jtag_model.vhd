--------------------------------------------------------------------------------
-- Gideon's Logic B.V. - Copyright 2026
--
-- Description: Simulation model of the JTAG block of the Altera Cyclone V, because
--              the vendor model is encrypted Verilog.
--------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;

entity cyclonev_jtag is
port (
    clkdruser, runidleuser, shiftuser, tckutap, tdiutap, tdo, tdocore,
    tmsutap, updateuser, usr1user : out std_logic;
    corectl, ntdopinena : in std_logic := '1';
    tck, tckcore, tdi, tdicore, tdouser, tdoutap, tms, tmscore : in std_logic := '0' );
end entity;

architecture model of cyclonev_jtag is
    signal ir       : std_logic_vector(9 downto 0);
    signal user_sel : std_logic;
    signal capture  : std_logic;
    signal shift    : std_logic;
    signal update   : std_logic;
begin
    i_tap: entity work.tap_model
    generic map (10, X"02B050DD", "0000000110")
    port map (tck, tms, tdi, tdo, ir, user_sel, tdouser, capture, shift, update);

    user_sel   <= '1' when ir = "0000001100" or ir = "0000001110" else '0';
    usr1user   <= '1' when ir = "0000001110" else '0';
    shiftuser  <= shift and user_sel;
    updateuser <= update and user_sel;
    clkdruser  <= tck or not ((capture or shift) and user_sel);
    tckutap    <= tck;
    tmsutap    <= tms;
    tdiutap    <= tdi;
end architecture;
