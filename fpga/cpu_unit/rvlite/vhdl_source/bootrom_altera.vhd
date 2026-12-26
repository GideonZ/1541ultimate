--------------------------------------------------------------------------------
-- Gideon's Logic B.V. - Copyright 2026
--
-- Description: Boot ROM for Altera. Same function as 'bootrom', but only the
--              data port can write. Quartus does not accept two write ports on
--              an initialized shared variable, and the instruction port never
--              writes.
--------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

use work.mem_bus_pkg.all;
use work.bootrom_pkg.all;

entity bootrom is
port
(
    clock       : in  std_logic;
    reset       : in  std_logic;
    ireq        : in  t_bram_req;
    iresp       : out t_bram_resp;
    dreq        : in  t_bram_req;
    dresp       : out t_bram_resp
);
end entity;

architecture altera of bootrom is
    constant g_depth_bits   : positive := 10; -- 4K

    signal ram : t_boot_data(0 to 2**g_depth_bits-1) := c_bootrom;

    attribute ramstyle         : string;
    attribute ramstyle of ram  : signal is "M10K";
begin
    process(clock)
    begin
        if rising_edge(clock) then
            if ireq.ena = '1' then
                iresp.data <= ram(to_integer(ireq.address(g_depth_bits+1 downto 2)));
            end if;

            if dreq.ena = '1' then
                dresp.data <= ram(to_integer(dreq.address(g_depth_bits+1 downto 2)));
                if dreq.wen = '1' then
                    ram(to_integer(dreq.address(g_depth_bits+1 downto 2))) <= dreq.data;
                end if;
            end if;
        end if;
    end process;
end architecture;
