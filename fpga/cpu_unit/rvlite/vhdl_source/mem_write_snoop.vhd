--------------------------------------------------------------------------------
-- Gideon's Logic B.V. - Copyright 2026
--
-- Description: Watches a 32-bit memory request port and reports every write
--              that the memory controller accepts, as a one-cycle pulse with
--              its byte address. The pulse drives the invalidation port of a
--              cache. Tap the port at the controller, after all masters are
--              arbitrated, so that every write is seen and in the order in
--              which memory executes it. Writes carrying 'g_own_tag' are not
--              reported: they come from the cache's own CPU, which updates
--              the cache itself.
--              A write is accepted in the cycle in which 'rack' is given with
--              its tag; the pulse follows one cycle later.
--------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

library work;
use work.mem_bus_pkg.all;

entity mem_write_snoop is
generic (
    g_own_tag   : std_logic_vector(7 downto 0) := X"21" );
port (
    clock       : in  std_logic;
    reset       : in  std_logic;

    req         : in  t_mem_req_32;
    resp        : in  t_mem_resp_32;

    inv_valid   : out std_logic;
    inv_addr    : out unsigned(25 downto 0) );
end entity;

architecture arch of mem_write_snoop is
begin
    process(clock)
    begin
        if rising_edge(clock) then
            inv_valid <= '0';
            if req.request = '1' and req.read_writen = '0' and resp.rack = '1' and
               resp.rack_tag = req.tag and req.tag /= g_own_tag then
                inv_valid <= '1';
            end if;
            inv_addr <= req.address;
            if reset = '1' then
                inv_valid <= '0';
            end if;
        end if;
    end process;
end architecture;
