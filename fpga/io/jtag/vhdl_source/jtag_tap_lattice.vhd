--------------------------------------------------------------------------------
-- Gideon's Logic B.V. - Copyright 2026
--
-- Description: RiscV debug transport through the JTAG port of a Lattice ECP5.
--              The registers use the JTAG instructions ER1 and ER2.
--
--  An ECP5 has only one JTAGG block, so this cannot be combined with the
--  jtag_client_lattice or with Reveal.
--
--  OpenOCD: irlen 8, riscv set_ir dtmcs 0x32, riscv set_ir dmi 0x38
--------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;

use work.core_pkg.all;

library ECP5U;
use ECP5U.components.all;

entity jtag_tap_lattice is
port (
    clock           : in  std_logic;
    dmi_req         : out t_dmi_req;
    dmi_resp        : in  t_dmi_resp
);
end entity;

architecture arch of jtag_tap_lattice is
    signal tck          : std_logic;
    signal jce1         : std_logic; -- Capture-DR or Shift-DR, with instruction ER1
    signal jce2         : std_logic; -- same, for ER2
    signal jshift       : std_logic;
    signal jupdate      : std_logic;
    signal jtdi         : std_logic;
    signal capture      : std_logic;
    signal update       : std_logic := '0';
    signal tdi          : std_logic := '0';
    signal tdo          : std_logic;
begin
    i_jtagg: JTAGG
    port map (
        jrstn       => open,
        jtdi        => jtdi,
        jtdo1       => tdo,
        jtdo2       => tdo,
        jshift      => jshift,
        jupdate     => jupdate,
        jce1        => jce1,
        jce2        => jce2,
        jrti1       => open,
        jrti2       => open,
        jtck        => tck
    );

    capture <= (jce1 or jce2) and not jshift;

    -- JTDI is registered on the rising edge in the JTAGG block. It is taken at the
    -- falling edge, and so it comes one clock later than the shift it belongs to.
    tdi     <= jtdi when falling_edge(tck);
    update  <= jupdate when falling_edge(tck);

    i_dtm: entity work.jtag_dtm
    generic map (
        g_late_tdi  => true )
    port map (
        tck         => tck,
        sel_dtmcs   => jce1,
        sel_dmi     => jce2,
        capture     => capture,
        shift       => jshift,
        update      => update,
        tdi         => tdi,
        tdo         => tdo,
        clock       => clock,
        dmi_req     => dmi_req,
        dmi_resp    => dmi_resp );
end architecture;
