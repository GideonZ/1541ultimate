--------------------------------------------------------------------------------
-- Gideon's Logic B.V. - Copyright 2026
--
-- Description: RiscV debug transport through the JTAG port of an Altera
--              Cyclone V. The registers use the JTAG instructions USER0 and
--              USER1. The four JTAG pins must be ports of the top level with
--              the names altera_reserved_tck, _tms, _tdi and _tdo.
--
--  This uses the JTAG block directly, and not sld_virtual_jtag, because OpenOCD
--  does not know the protocol of the SLD hub. There is only one JTAG block, so
--  it cannot be combined with SignalTap, a Nios II debug port or the
--  jtag_client.
--
--  The block does not tell when the TAP is in Capture-DR, so the state of the
--  TAP is followed here with TMS.
--
--  OpenOCD: irlen 10, riscv set_ir dtmcs 0x0C, riscv set_ir dmi 0x0E
--------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;

use work.core_pkg.all;

library cyclonev;
use cyclonev.all;

entity jtag_tap_altera is
port (
    altera_reserved_tck : in  std_logic;
    altera_reserved_tms : in  std_logic;
    altera_reserved_tdi : in  std_logic;
    altera_reserved_tdo : out std_logic;

    clock           : in  std_logic;
    dmi_req         : out t_dmi_req;
    dmi_resp        : in  t_dmi_resp
);
end entity;

architecture arch of jtag_tap_altera is
    type t_tap is (reset, idle, select_dr, capture_dr, shift_dr, exit1_dr, pause_dr, exit2_dr, update_dr,
                   select_ir, capture_ir, shift_ir, exit1_ir, pause_ir, exit2_ir, update_ir);
    signal tap          : t_tap := reset;

    signal tck          : std_logic;
    signal tms          : std_logic;
    signal tdi          : std_logic;
    signal tdo          : std_logic;
    signal shift        : std_logic; -- Shift-DR, with instruction USER0 or USER1
    signal sel_user0    : std_logic;
    signal sel_user1    : std_logic;
    signal capture      : std_logic;
    signal update       : std_logic;

    -- Quartus has no package in library cyclonev that declares this
    component cyclonev_jtag
    port (
        tms, tck, tdi   : in  std_logic;
        tdouser         : in  std_logic;
        tdo             : out std_logic;
        tmsutap         : out std_logic;
        tckutap         : out std_logic;
        tdiutap         : out std_logic;
        shiftuser       : out std_logic;
        clkdruser       : out std_logic;
        updateuser      : out std_logic;
        runidleuser     : out std_logic;
        usr1user        : out std_logic );
    end component;

    function choose(s : std_logic; a, b : t_tap) return t_tap is
    begin
        if s = '1' then return a; end if;
        return b;
    end function;
begin
    i_jtag: cyclonev_jtag
    port map (
        tck         => altera_reserved_tck,
        tms         => altera_reserved_tms,
        tdi         => altera_reserved_tdi,
        tdo         => altera_reserved_tdo,
        tdouser     => tdo,
        tckutap     => tck,
        tmsutap     => tms,
        tdiutap     => tdi,
        shiftuser   => shift,
        usr1user    => sel_user1,
        clkdruser   => open,
        updateuser  => open,
        runidleuser => open );

    process(tck)
    begin
        if rising_edge(tck) then
            case tap is                 --  tms = 1     tms = 0
            when reset      => tap <= choose(tms, reset,     idle);
            when idle       => tap <= choose(tms, select_dr, idle);
            when select_dr  => tap <= choose(tms, select_ir, capture_dr);
            when capture_dr => tap <= choose(tms, exit1_dr,  shift_dr);
            when shift_dr   => tap <= choose(tms, exit1_dr,  shift_dr);
            when exit1_dr   => tap <= choose(tms, update_dr, pause_dr);
            when pause_dr   => tap <= choose(tms, exit2_dr,  pause_dr);
            when exit2_dr   => tap <= choose(tms, update_dr, shift_dr);
            when update_dr  => tap <= choose(tms, select_dr, idle);
            when select_ir  => tap <= choose(tms, reset,     capture_ir);
            when capture_ir => tap <= choose(tms, exit1_ir,  shift_ir);
            when shift_ir   => tap <= choose(tms, exit1_ir,  shift_ir);
            when exit1_ir   => tap <= choose(tms, update_ir, pause_ir);
            when pause_ir   => tap <= choose(tms, exit2_ir,  pause_ir);
            when exit2_ir   => tap <= choose(tms, update_ir, shift_ir);
            when update_ir  => tap <= choose(tms, select_dr, idle);
            end case;
        end if;
    end process;

    capture   <= '1' when tap = capture_dr else '0';
    update    <= '1' when tap = update_dr else '0';
    -- Also high for other instructions than USER0; harmless, because 'shift' is not.
    sel_user0 <= not sel_user1;

    i_dtm: entity work.jtag_dtm
    port map (
        tck         => tck,
        sel_dtmcs   => sel_user0,
        sel_dmi     => sel_user1,
        capture     => capture,
        shift       => shift,
        update      => update,
        tdi         => tdi,
        tdo         => tdo,
        clock       => clock,
        dmi_req     => dmi_req,
        dmi_resp    => dmi_resp );
end architecture;
