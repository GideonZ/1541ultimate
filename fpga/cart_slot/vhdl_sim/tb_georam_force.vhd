--------------------------------------------------------------------------------
-- tb_georam_force -- a GeoRAM has to stay there when the cartridge is forced.
--
-- A DMA load swaps the configured cartridge for the loader's 8K cartridge.
-- When the loader has switched itself off, the firmware puts the configured
-- type back and writes the force bit, as the machine is running and there is
-- no reset to take the type over. A force outside of a reset leaves a
-- cartridge switched off, for the freezer to switch on. A GeoRAM has no
-- freezer, so it stayed off until the next reset (#400).
--
-- Drives all_carts_v5 through that sequence and checks that the DE00 window is
-- served and writable afterwards, and that a cartridge with a ROM is still
-- left off by a force.
--
--   ./run_georam_force.sh
--------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

use work.slot_bus_pkg.all;
use work.io_bus_pkg.all;

entity tb_georam_force is
end entity;

architecture arch of tb_georam_force is
    constant c_normal       : std_logic_vector(4 downto 0) := "00001";
    constant c_georam       : std_logic_vector(4 downto 0) := "11111";
    -- Final Cartridge, Final Cartridge III, Super Snapshot 5, Action Replay, KCS
    type t_types is array(natural range <>) of std_logic_vector(4 downto 0);
    constant c_freezers     : t_types := ("11000", "11001", "11010", "11011", "11100");
    constant c_variant_8k   : std_logic_vector(2 downto 0) := "010";
    constant c_georam_base  : std_logic_vector(27 downto 0) := X"1000000";

    signal clock       : std_logic := '0';
    signal reset       : std_logic := '1';
    signal stopped     : boolean := false;

    signal slot_req    : t_slot_req := c_slot_req_init;
    signal slot_resp   : t_slot_resp;
    signal io_req      : t_io_req := c_io_req_init;
    signal io_resp     : t_io_resp;

    signal cart_logic  : std_logic_vector(4 downto 0) := c_georam;
    signal cart_var    : std_logic_vector(2 downto 0) := "000";
    signal cart_force  : std_logic := '0';

    signal serve_rom   : std_logic;
    signal serve_io1   : std_logic;
    signal serve_io2   : std_logic;
    signal serve_128   : std_logic;
    signal serve_vic   : std_logic;
    signal serve_en    : std_logic;
    signal allow_write : std_logic;
    signal mem_addr    : unsigned(25 downto 0);
    signal exrom_n     : std_logic;
    signal game_n      : std_logic;
    signal irq_n       : std_logic;
    signal nmi_n       : std_logic;
    signal cart_led    : std_logic;
    signal cart_active : std_logic;
    signal freezer_ena : std_logic;
    signal unfreeze    : std_logic;

    signal rst_in      : std_logic := '0';
begin
    clock <= not clock after 10 ns when not stopped;
    reset <= '1', '0' after 200 ns;

    i_dut: entity work.all_carts_v5
    generic map (
        g_register_addr => false,
        g_eeprom        => false,
        g_max_cart_bits => 22,
        g_georam_base   => c_georam_base )
    port map (
        clock          => clock,
        reset          => reset,
        io_req_eeprom  => io_req,
        io_resp_eeprom => io_resp,
        RST_in         => rst_in,
        c64_reset      => '0',
        kernal_enable  => '0',
        kernal_area    => '0',
        freeze_trig    => '0',
        freeze_act     => '0',
        freezer_ena    => freezer_ena,
        unfreeze       => unfreeze,
        cart_active    => cart_active,
        cart_kill      => '0',
        cart_logic     => cart_logic,
        cart_variant   => cart_var,
        cart_force     => cart_force,
        slot_req       => slot_req,
        slot_resp      => slot_resp,
        epyx_timeout   => '0',
        serve_enable   => serve_en,
        serve_vic      => serve_vic,
        serve_128      => serve_128,
        serve_rom      => serve_rom,
        serve_io1      => serve_io1,
        serve_io2      => serve_io2,
        allow_write    => allow_write,
        mem_req        => '0',
        mem_addr       => mem_addr,
        phi2           => '0',
        irq_n          => irq_n,
        nmi_n          => nmi_n,
        exrom_n        => exrom_n,
        game_n         => game_n,
        CART_LEDn      => cart_led,
        size_ctrl      => "001" );

    main: process
        variable n_err : integer := 0;

        procedure tick is
        begin
            wait until clock = '1';
        end procedure;

        procedure io_wr(addr : in std_logic_vector(15 downto 0);
                        data : in std_logic_vector(7 downto 0)) is
        begin
            tick;
            slot_req.io_address <= unsigned(addr);
            slot_req.data       <= data;
            slot_req.io_write   <= '1';
            tick;
            slot_req.io_write   <= '0';
            tick;
        end procedure;

        procedure bus_at(addr : in std_logic_vector(15 downto 0)) is
        begin
            slot_req.bus_address <= unsigned(addr);
            tick; tick;
            wait for 1 ns;
        end procedure;

        procedure check(cond : in boolean; msg : in string) is
        begin
            if not cond then
                n_err := n_err + 1;
                report "FAIL: " & msg severity error;
            end if;
        end procedure;

        -- The type is taken over while the cartridge is in reset.
        procedure cart_reset(logic   : in std_logic_vector(4 downto 0);
                             variant : in std_logic_vector(2 downto 0)) is
        begin
            tick;
            cart_logic <= logic;
            cart_var   <= variant;
            rst_in     <= '1';
            tick; tick;
            rst_in     <= '0';
            tick; tick;
        end procedure;

        -- Or by the force bit, which the register holds for one clock.
        procedure cart_forced(logic   : in std_logic_vector(4 downto 0);
                              variant : in std_logic_vector(2 downto 0)) is
        begin
            tick;
            cart_logic <= logic;
            cart_var   <= variant;
            tick;
            cart_force <= '1';
            tick;
            cart_force <= '0';
            tick; tick;
        end procedure;

        -- What the loader's cartridge does when it is done: bit 6 of DFFF.
        procedure loader_switches_itself_off is
        begin
            io_wr(X"DFFF", X"40");
        end procedure;

        procedure check_georam_there(situation : in string) is
        begin
            bus_at(X"DE00");
            check(serve_en = '1', situation & ": the bus must be served");
            check(serve_io1 = '1', situation & ": the DE00 window must be served");
            check(allow_write = '1', situation & ": the DE00 window must be writable");
            check(mem_addr(25 downto 24) = unsigned(c_georam_base(25 downto 24)),
                  situation & ": the DE00 window must lie in the GeoRAM's memory");
        end procedure;
    begin
        wait until reset = '0';
        tick; tick;

        ------------------------------------------------------------------
        report "control: a GeoRAM after a reset" severity note;
        ------------------------------------------------------------------
        cart_reset(c_georam, "000");
        check_georam_there("after a reset");

        ------------------------------------------------------------------
        report "control: the loader's cartridge, and it switches itself off" severity note;
        ------------------------------------------------------------------
        cart_reset(c_normal, c_variant_8k);
        bus_at(X"8000");
        check(serve_en = '1', "the loader's cartridge must be on after its reset");
        check(exrom_n = '0', "the loader's cartridge must map its ROM");
        loader_switches_itself_off;
        bus_at(X"8000");
        check(serve_en = '0', "the loader's cartridge must be off after the write to DFFF");

        ------------------------------------------------------------------
        report "the GeoRAM is put back with the force bit" severity note;
        ------------------------------------------------------------------
        cart_forced(c_georam, "000");
        check_georam_there("after the force");

        -- The page registers work, and the force has cleared them.
        check(mem_addr(21 downto 8) = 0, "the force must leave the GeoRAM on its first page");
        io_wr(X"DFFE", X"05");
        bus_at(X"DE00");
        check(mem_addr(13 downto 8) = 5, "DFFE must select the page");

        ------------------------------------------------------------------
        report "a cartridge with a ROM is still left off by the force" severity note;
        ------------------------------------------------------------------
        cart_reset(c_normal, c_variant_8k);
        loader_switches_itself_off;
        cart_forced(c_normal, c_variant_8k);
        bus_at(X"8000");
        check(serve_en = '0', "a forced 8K cartridge must stay off");

        ------------------------------------------------------------------
        report "a freezer is still left off by the force, for its button to switch on" severity note;
        ------------------------------------------------------------------
        for i in c_freezers'range loop
            cart_reset(c_normal, c_variant_8k);
            loader_switches_itself_off;
            cart_forced(c_freezers(i), "000");
            bus_at(X"8000");
            check(serve_en = '0', "a forced freezer must stay off, type " & integer'image(to_integer(unsigned(c_freezers(i)))));
        end loop;

        ------------------------------------------------------------------
        if n_err = 0 then
            report "tb_georam_force: all checks passed" severity note;
        else
            report "tb_georam_force: " & integer'image(n_err) & " check(s) failed" severity failure;
        end if;
        stopped <= true;
        wait;
    end process;
end architecture;
