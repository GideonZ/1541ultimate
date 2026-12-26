--------------------------------------------------------------------------------
-- Gideon's Logic B.V. - Copyright 2026
--
-- Description: Checks that the CPU does not lose stores while DMA writes to a
--              line that is in the data cache. The CPU stores 1, 2, 3.. in a
--              loop, and each value should arrive in memory exactly once.
--              The load just before the store causes a hazard, such that there
--              is no valid instruction in writeback when the store is executed.
--------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use ieee.math_real.all;

library work;
use work.mem_bus_pkg.all;
use work.io_bus_pkg.all;

entity tb_dcache_dma is
generic (
    g_forwarding : boolean := false );
end entity;

architecture test of tb_dcache_dma is
    type t_words is array(natural range <>) of std_logic_vector(31 downto 0);
    constant c_program : t_words := (
        X"00004437",    --     lui   s0, 0x4
        X"00000493",    --     li    s1, 0
        X"00000313",    --     li    t1, 0
        X"00130313",    -- 1:  addi  t1, t1, 1
        X"00042503",    --     lw    a0, 0(s0)     (reads 0)
        X"60652023",    --     sw    t1, 0x600(a0)
        X"FF5FF06F" );  --     j     1b

    constant c_tag_cpu  : std_logic_vector(7 downto 0) := X"21";
    constant c_tag_dma  : std_logic_vector(7 downto 0) := X"55";

    signal clock        : std_logic := '0';
    signal reset        : std_logic := '1';
    signal cpu_req      : t_mem_req_32;
    signal cpu_resp     : t_mem_resp_32;
    signal dma_req      : t_mem_req_32 := c_mem_req_32_init;
    signal dma_resp     : t_mem_resp_32;
    signal mem_req      : t_mem_req_32;
    signal mem_resp     : t_mem_resp_32 := c_mem_resp_32_init;
    signal stores       : natural := 0;
    signal dma_writes   : natural := 0;
    signal done         : boolean := false;
begin
    clock <= not clock after 5 ns when not done else '0';
    reset <= '1', '0' after 100 ns;

    i_cpu: entity work.rvlite_wrapper
    generic map (
        g_start_addr  => X"00000000",
        g_bootrom     => false,
        g_line_icache => true,
        g_dcache      => true,
        g_forwarding  => g_forwarding,
        g_tag_d       => c_tag_cpu
    )
    port map (
        clock         => clock,
        reset         => reset,
        io_req        => open,
        io_resp       => c_io_resp_init,
        io_busy       => open,
        mem_req       => cpu_req,
        mem_resp      => cpu_resp,
        snoop_req     => mem_req,
        snoop_resp    => mem_resp
    );

    i_arb: entity work.mem_bus_arbiter_pri_32
    generic map (
        g_registered => false,
        g_ports      => 2
    )
    port map (
        clock        => clock,
        reset        => reset,
        inhibit      => '0',
        reqs(0)      => dma_req,
        reqs(1)      => cpu_req,
        resps(0)     => dma_resp,
        resps(1)     => cpu_resp,
        req          => mem_req,
        resp         => mem_resp
    );

    -- DMA writes to the line that the CPU reads
    p_dma: process(clock)
        variable seed1, seed2 : positive := 7;
        variable rnd          : real;
    begin
        if rising_edge(clock) then
            uniform(seed1, seed2, rnd);
            if dma_resp.rack = '1' and dma_resp.rack_tag = c_tag_dma then
                dma_req.request <= '0';
                dma_writes <= dma_writes + 1;
            elsif rnd < 0.05 and reset = '0' then
                dma_req.request     <= '1';
                dma_req.read_writen <= '0';
                dma_req.tag         <= c_tag_dma;
                dma_req.byte_en     <= "1111";
                dma_req.address     <= to_unsigned(16#4000#, dma_req.address'length);
            end if;
        end if;
    end process;

    -- Memory; always ready, and reads zero outside of the program
    mem_resp.rack     <= mem_req.request;
    mem_resp.rack_tag <= mem_req.tag when mem_req.request = '1' else X"00";

    p_mem: process(clock)
        variable req1, req2 : t_mem_req_32 := c_mem_req_32_init;
        variable index      : natural;
    begin
        if rising_edge(clock) then
            mem_resp.dack_tag <= X"00";
            mem_resp.data     <= X"00000000";
            if req2.request = '1' and req2.read_writen = '1' then
                mem_resp.dack_tag <= req2.tag;
                index := to_integer(req2.address) / 4;
                if index < c_program'length then
                    mem_resp.data <= c_program(index);
                end if;
            end if;
            req2 := req1;
            req1 := mem_req;

            if reset = '0' and mem_req.request = '1' and mem_req.read_writen = '0' and mem_req.tag = c_tag_cpu then
                assert to_integer(unsigned(mem_req.data)) = stores + 1
                    report "Store lost or repeated: expected " & integer'image(stores + 1) &
                           ", got " & integer'image(to_integer(unsigned(mem_req.data)))
                    severity failure;
                stores <= stores + 1;
            end if;
        end if;
    end process;

    process
    begin
        wait for 500 us;
        assert stores > 1000 and dma_writes > 1000
            report "Too little activity" severity failure;
        report "tb_dcache_dma: test passed, " & integer'image(stores) & " stores, " &
               integer'image(dma_writes) & " DMA writes";
        done <= true;
        wait;
    end process;
end architecture;
