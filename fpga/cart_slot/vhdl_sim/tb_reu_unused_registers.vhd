--------------------------------------------------------------------------------
-- A 17xx answers on all 32 addresses of its register block, and with $FF on the
-- 21 of them that hold no register. A program that looks for a REU reads them.
--------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

library work;
use work.dma_bus_pkg.all;
use work.mem_bus_pkg.all;
use work.slot_bus_pkg.all;

entity tb_reu_unused_registers is
end entity;

architecture test of tb_reu_unused_registers is
    signal clock        : std_logic := '0';
    signal reset        : std_logic := '1';
    signal finished     : boolean := false;
    signal slot_req     : t_slot_req := c_slot_req_init;
    signal slot_resp    : t_slot_resp;
begin
    clock <= not clock after 10 ns when not finished;

    i_reu: entity work.reu
    generic map (
        g_extended      => false )
    port map (
        clock           => clock,
        reset           => reset,
        slot_req        => slot_req,
        slot_resp       => slot_resp,
        write_ff00      => '0',
        phi2_tick       => '0',
        reu_dma_n       => open,
        size_ctrl       => "111",
        enable          => '1',
        inhibit         => '0',
        mem_req         => open,
        mem_resp        => c_mem_resp_init,
        dma_req         => open,
        dma_resp        => c_dma_resp_init );

    process
        variable failures : natural := 0;
    begin
        wait for 100 ns;
        reset <= '0';
        wait for 100 ns;
        for reg in 0 to 31 loop
            slot_req.bus_address <= to_unsigned(16#DF00# + reg, 16);
            wait for 40 ns;
            if slot_resp.reg_output /= '1' then
                report "register " & integer'image(reg) & ": the REU does not answer" severity error;
                failures := failures + 1;
            elsif reg > 10 and slot_resp.data /= X"FF" then
                report "register " & integer'image(reg) & ": not $FF" severity error;
                failures := failures + 1;
            end if;
        end loop;
        slot_req.bus_address <= X"DF20";
        wait for 40 ns;
        assert slot_resp.reg_output = '0' report "the REU answers at $DF20" severity failure;
        assert failures = 0 report integer'image(failures) & " of 32 addresses wrong" severity failure;
        report "the REU answers on all 32 addresses, with $FF where there is no register";
        finished <= true;
        wait;
    end process;
end architecture;
