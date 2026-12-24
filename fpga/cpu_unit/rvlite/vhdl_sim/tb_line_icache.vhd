--------------------------------------------------------------------------------
-- Gideon's Logic B.V. - Copyright 2026
--
-- Description: Self checking testbench for line_icache, driven by the fetch
--              stage. Every instruction word equals its own address, so each
--              delivered instruction can be checked against the program
--              counter. The memory model accepts requests at random moments,
--              keeps several reads in flight and returns them in order after a
--              random latency. The CPU stalls at random and branches at random
--              into cached code (aliased, to force evictions), uncached memory
--              and the boot ROM.
--------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use ieee.math_real.all;

library work;
use work.core_pkg.all;
use work.mem_bus_pkg.all;
use work.tl_string_util_pkg.all;

library std;
use std.textio.all;

entity tb_line_icache is
generic (
    g_mem_64    : boolean := false;
    g_line_bits : natural := 5;
    g_branches  : natural := 4000 );
end entity;

architecture run of tb_line_icache is
    signal clock        : std_logic := '0';
    signal reset        : std_logic;
    signal rdy_i        : std_logic := '1';
    signal fetch_i      : t_fetch_in := (branch => '0', branch_target => (others => '0'));
    signal fetch_o      : t_fetch_out;
    signal cpu_req      : t_imem_req;
    signal cpu_resp     : t_imem_resp;
    signal mem_req      : t_mem_req_32;
    signal mem_resp     : t_mem_resp_32 := c_mem_resp_32_init;
    signal mem_req_64   : t_mem_req_64;
    signal mem_resp_64  : t_mem_resp_64 := c_mem_resp_64_init;
    signal bram_req     : t_bram_req;
    signal bram_resp    : t_bram_resp;

    signal accept_ok    : std_logic := '0';
    signal done         : boolean := false;
    signal checked      : natural := 0;
    signal errors       : natural := 0;
    signal beats        : natural := 0;

    type t_tag_array  is array(natural range <>) of std_logic_vector(8 downto 0);
    type t_adr_array  is array(natural range <>) of unsigned(27 downto 0);
    type t_time_array is array(natural range <>) of natural;
begin
    clock <= not clock after 5 ns when not done;
    reset <= '1', '0' after 100 ns;

    i_fetch: entity work.fetch
    generic map (
        g_start_addr => X"80000000" )
    port map (
        fetch_o => fetch_o,
        fetch_i => fetch_i,
        imem_o  => cpu_req,
        imem_i  => cpu_resp,
        reset   => reset,
        rdy_i   => rdy_i,
        clock   => clock );

    i_cache: entity work.line_icache
    generic map (
        g_size_bits => 11,
        g_line_bits => g_line_bits,
        g_mem_64    => g_mem_64,
        g_tag       => X"20",
        g_bootrom   => true,
        g_bootaddr  => X"8000" )
    port map (
        clock       => clock,
        reset       => reset,
        cpu_req     => cpu_req,
        cpu_resp    => cpu_resp,
        mem_req     => mem_req,
        mem_resp    => mem_resp,
        mem_req_64  => mem_req_64,
        mem_resp_64 => mem_resp_64,
        bram_req    => bram_req,
        bram_resp   => bram_resp );

    -- boot ROM model: one cycle latency
    process(clock)
    begin
        if rising_edge(clock) then
            if bram_req.ena = '1' then
                bram_resp.data <= X"8000" & std_logic_vector(bram_req.address) & "00";
            end if;
        end if;
    end process;

    -- memory model: rack is combinational, as in the DDR controllers
    mem_resp.rack        <= mem_req.request and accept_ok;
    mem_resp.rack_tag    <= mem_req.tag when mem_req.request = '1' and accept_ok = '1' else X"00";
    mem_resp_64.rack     <= mem_req_64.request and accept_ok;
    mem_resp_64.rack_tag <= mem_req_64.tag when mem_req_64.request = '1' and accept_ok = '1' else "000000000";

    process(clock)
        constant c_depth : natural := 64;
        variable s1, s2  : positive := 7;
        variable r       : real;
        variable tags    : t_tag_array(0 to c_depth-1);
        variable adrs    : t_adr_array(0 to c_depth-1);
        variable due     : t_time_array(0 to c_depth-1);
        variable wr, rd, cnt : natural := 0;
        variable now_c   : natural := 0;
        variable last    : natural := 0;
        variable a       : unsigned(27 downto 0);
    begin
        if rising_edge(clock) then
            now_c := now_c + 1;
            -- accept the request presented in this cycle
            if g_mem_64 then
                if mem_resp_64.rack = '1' then
                    a := mem_req_64.address & '0';
                    assert a(2 downto 0) = "000" report "unaligned 64-bit beat" severity error;
                    tags(wr) := mem_req_64.tag;
                    adrs(wr) := a;
                end if;
            else
                if mem_resp.rack = '1' then
                    a := "00" & mem_req.address;
                    assert a(1 downto 0) = "00" report "unaligned 32-bit beat" severity error;
                    tags(wr) := '0' & mem_req.tag;
                    adrs(wr) := a;
                end if;
            end if;
            if (g_mem_64 and mem_resp_64.rack = '1') or (not g_mem_64 and mem_resp.rack = '1') then
                uniform(s1, s2, r);
                if now_c + 6 + integer(r * 10.0) > last then -- in order
                    last := now_c + 6 + integer(r * 10.0);
                else
                    last := last + 1;
                end if;
                due(wr) := last;
                wr := (wr + 1) mod c_depth;
                cnt := cnt + 1;
                beats <= beats + 1;
                assert cnt < c_depth report "memory model overflow" severity failure;
            end if;

            -- return the oldest read when it is due
            mem_resp.dack_tag    <= X"00";
            mem_resp_64.dack_tag <= "000000000";
            if cnt > 0 and due(rd) <= now_c then
                a := adrs(rd);
                mem_resp.dack_tag    <= tags(rd)(7 downto 0);
                mem_resp.data        <= std_logic_vector(resize(a, 32));
                mem_resp_64.dack_tag <= tags(rd);
                mem_resp_64.data     <= std_logic_vector(resize(a + 4, 32)) & std_logic_vector(resize(a, 32));
                rd := (rd + 1) mod c_depth;
                cnt := cnt - 1;
            end if;

            uniform(s1, s2, r);
            if r < 0.7 then accept_ok <= '1'; else accept_ok <= '0'; end if;
        end if;
    end process;

    -- random CPU stalls
    process(clock)
        variable s1, s2 : positive := 3;
        variable r      : real;
    begin
        if rising_edge(clock) then
            uniform(s1, s2, r);
            if r < 0.8 then rdy_i <= '1'; else rdy_i <= '0'; end if;
        end if;
    end process;

    -- random branches
    process
        variable s1, s2 : positive := 11;
        variable r, t   : real;
        variable target : unsigned(31 downto 0);
    begin
        wait until reset = '0';
        for i in 1 to g_branches loop
            uniform(s1, s2, r);
            for j in 1 to 5 + integer(r * 60.0) loop
                wait until rising_edge(clock);
            end loop;
            uniform(s1, s2, r);
            uniform(s1, s2, t);
            if r < 0.50 then -- loops: a few hot targets that stay cached
                target := to_unsigned(integer(t * 7.0) * 196, 32);
            elsif r < 0.80 then -- cached; 8 KB range over a 2 KB cache gives conflicts
                target := to_unsigned(integer(t * 8191.0), 32);
            elsif r < 0.93 then -- uncached memory
                target := X"02000000" + to_unsigned(integer(t * 4095.0), 32);
            else -- boot ROM
                target := X"80000000" + to_unsigned(integer(t * 4095.0), 32);
            end if;
            target(1 downto 0) := "00";
            fetch_i.branch        <= '1';
            fetch_i.branch_target <= std_logic_vector(target);
            wait until rising_edge(clock);
            fetch_i.branch        <= '0';
        end loop;
        wait until rising_edge(clock);
        done <= true;
        wait;
    end process;

    -- checker
    process(clock)
        variable expected : std_logic_vector(31 downto 0) := X"80000000";
    begin
        if rising_edge(clock) then
            if rdy_i = '1' and fetch_o.inst_valid = '1' then
                if fetch_o.program_counter /= expected or fetch_o.instruction /= expected then
                    if errors < 10 then
                        report "Mismatch: expected " & hstr(expected) & " pc " & hstr(fetch_o.program_counter) &
                               " inst " & hstr(fetch_o.instruction) severity error;
                    end if;
                    errors <= errors + 1;
                end if;
                checked  <= checked + 1;
                expected := std_logic_vector(unsigned(expected) + 4);
            end if;
            if fetch_i.branch = '1' then
                expected := fetch_i.branch_target;
            end if;
        end if;
    end process;

    process
        variable cycles : natural := 0;
    begin
        wait until reset = '0';
        while not done loop
            wait until rising_edge(clock) or done;
            cycles := cycles + 1;
        end loop;
        report "mem_64=" & boolean'image(g_mem_64) & " line_bits=" & integer'image(g_line_bits) &
               ": checked " & integer'image(checked) & " instructions in " & integer'image(cycles) &
               " cycles, " & integer'image(beats) & " memory beats, " & integer'image(errors) & " errors"
               severity note;
        assert errors = 0 report "TEST FAILED" severity failure;
        assert checked > 30000 report "TEST FAILED: too few instructions checked" severity failure;
        wait;
    end process;
end architecture;
