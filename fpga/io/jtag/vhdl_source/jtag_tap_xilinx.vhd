--------------------------------------------------------------------------------
-- Gideon's Logic B.V. - Copyright 2026
--
-- Description: RiscV debug transport through the JTAG port of a 7-Series Xilinx
--              FPGA. The registers use the JTAG instructions USER2 and USER3.
--              USER4 is for the jtag_client, and USER1 for the Vivado debug hub.
--
--  OpenOCD: irlen 6, riscv set_ir dtmcs 0x03, riscv set_ir dmi 0x22
--------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;

use work.core_pkg.all;

entity jtag_tap_xilinx is
generic (
    g_chain_dtmcs   : integer := 2;
    g_chain_dmi     : integer := 3
);
port (
    clock           : in  std_logic;
    dmi_req         : out t_dmi_req;
    dmi_resp        : in  t_dmi_resp
);
end entity;

architecture arch of jtag_tap_xilinx is
    component BSCANE2
    generic (
        DISABLE_JTAG : string := "FALSE";
        JTAG_CHAIN : integer := 1
    );
    port (
        CAPTURE  : out std_ulogic := 'H';
        DRCK     : out std_ulogic := 'H';
        RESET    : out std_ulogic := 'H';
        RUNTEST  : out std_ulogic := 'L';
        SEL      : out std_ulogic := 'L';
        SHIFT    : out std_ulogic := 'L';
        TCK      : out std_ulogic := 'L';
        TDI      : out std_ulogic := 'L';
        TMS      : out std_ulogic := 'L';
        UPDATE   : out std_ulogic := 'L';
        TDO      : in  std_ulogic := 'X'
    );
    end component;
    attribute BOX_TYPE : string;
    attribute BOX_TYPE of BSCANE2 : component is "PRIMITIVE";

    signal tck          : std_logic;
    signal sel_dtmcs    : std_logic;
    signal sel_dmi      : std_logic;
    signal capture      : std_logic;
    signal shift        : std_logic;
    signal update       : std_logic;
    signal tdi          : std_logic;
    signal tdo          : std_logic;
begin
    -- The TAP state and tck are the same on all BSCANE2 blocks, only SEL differs.
    i_dtmcs: BSCANE2
    generic map (
        DISABLE_JTAG => "FALSE",
        JTAG_CHAIN   => g_chain_dtmcs )
    port map (
        CAPTURE  => open,
        DRCK     => open,
        RESET    => open,
        RUNTEST  => open,
        SEL      => sel_dtmcs,
        SHIFT    => open,
        TCK      => open,
        TDI      => open,
        TMS      => open,
        UPDATE   => open,
        TDO      => tdo );

    i_dmi: BSCANE2
    generic map (
        DISABLE_JTAG => "FALSE",
        JTAG_CHAIN   => g_chain_dmi )
    port map (
        CAPTURE  => capture,
        DRCK     => open,
        RESET    => open,
        RUNTEST  => open,
        SEL      => sel_dmi,
        SHIFT    => shift,
        TCK      => tck,
        TDI      => tdi,
        TMS      => open,
        UPDATE   => update,
        TDO      => tdo );

    i_dtm: entity work.jtag_dtm
    port map (
        tck         => tck,
        sel_dtmcs   => sel_dtmcs,
        sel_dmi     => sel_dmi,
        capture     => capture,
        shift       => shift,
        update      => update,
        tdi         => tdi,
        tdo         => tdo,
        clock       => clock,
        dmi_req     => dmi_req,
        dmi_resp    => dmi_resp );
end architecture;
