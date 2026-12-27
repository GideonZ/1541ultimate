--------------------------------------------------------------------------------
-- Gideon's Logic B.V. - Copyright 2026
--
-- Description: Self checking testbench for line_dcache with a DMA master that
--              writes the same memory. The cache, the data side bus_converter
--              and a DMA master share one memory port through the priority
--              arbiter, with the DMA master first, so that its writes come in
--              between the reads of a fill; mem_write_snoop taps that port and
--              drives the cache's invalidation port.
--              Even words belong to the DMA master, odd words to the CPU, so
--              that both write into the same lines. A CPU load of a CPU word
--              must return exactly what the CPU stored last. A CPU load of a
--              DMA word must return a value that the word held at some moment
--              no earlier than c_slack cycles before the load was accepted;
--              c_slack covers the invalidation latency. The memory model
--              accepts requests at random moments and returns reads in order
--              after a random latency, with the data as it was when the read
--              was accepted.
--              With g_snoop false the invalidation port is left unconnected,
--              and the stale loads this causes are counted as errors.
--------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use ieee.math_real.all;

library work;
use work.core_pkg.all;
use work.mem_bus_pkg.all;
use work.io_bus_pkg.all;

entity tb_line_dcache is
generic (
    g_snoop     : boolean := true;
    g_early     : boolean := false;     -- g_early_restart of the cache
    g_posted    : boolean := true;      -- g_posted_stores of the cache
    g_dma_rate  : real := 0.3;      -- chance per cycle that the DMA master issues a write
    g_chase     : real := 0.3;      -- chance that it writes the line of the last fill
    g_loads     : natural := 40000 );
end entity;

architecture run of tb_line_dcache is
    constant c_words    : natural := 4096;  -- 16 KB of test memory, 8x the cache size
    constant c_hot      : natural := 128;   -- 512 bytes that stay cached
    constant c_slack    : natural := 4;
    constant c_hist     : natural := 16;
    constant c_tag_dma  : std_logic_vector(7 downto 0) := X"30";

    signal clock        : std_logic := '0';
    signal reset        : std_logic;
    signal done         : boolean := false;

    signal cpu_req      : t_dmem_req := (dat_o => (others => '0'), adr_o => (others => '0'),
                                         sel_o => "0000", we_o => '0', ena_o => '0');
    signal cpu_resp     : t_dmem_resp;
    signal bc_req       : t_dmem_req;
    signal bc_resp      : t_dmem_resp;
    signal bc_mem_req   : t_mem_req_32;
    signal bc_mem_resp  : t_mem_resp_32;
    signal fill_req     : t_mem_req_32;
    signal fill_resp    : t_mem_resp_32;
    signal dma_req      : t_mem_req_32 := c_mem_req_32_init;
    signal dma_resp     : t_mem_resp_32;
    signal mem_req      : t_mem_req_32;
    signal mem_resp     : t_mem_resp_32 := c_mem_resp_32_init;
    signal bram_resp    : t_bram_resp := (data => (others => '0'));
    signal accept_ok    : std_logic := '0';

    signal snoop_valid  : std_logic;
    signal snoop_addr   : unsigned(25 downto 0);
    signal inv_valid    : std_logic;
    signal inv_addr     : unsigned(25 downto 0);

    type t_word_array is array(natural range <>) of std_logic_vector(31 downto 0);
    type t_nat_array  is array(natural range <>) of natural;
    type t_hval_array is array(0 to c_words-1, 0 to c_hist-1) of std_logic_vector(31 downto 0);
    type t_htim_array is array(0 to c_words-1, 0 to c_hist-1) of natural;
begin
    clock <= not clock after 5 ns when not done;
    reset <= '1', '0' after 100 ns;

    i_cache: entity work.line_dcache
    generic map (
        g_size_bits => 11,
        g_line_bits => 5,
        g_early_restart => g_early,
        g_posted_stores => g_posted,
        g_tag       => X"21" )
    port map (
        clock       => clock,
        reset       => reset,
        cpu_req     => cpu_req,
        cpu_resp    => cpu_resp,
        bc_req      => bc_req,
        bc_resp     => bc_resp,
        mem_req     => fill_req,
        mem_resp    => fill_resp,
        inv_valid   => inv_valid,
        inv_addr    => inv_addr );

    i_bc: entity work.bus_converter
    generic map (
        g_tag        => X"21",
        g_support_io => false )
    port map (
        clock        => clock,
        reset        => reset,
        dmem_req     => bc_req,
        dmem_resp    => bc_resp,
        mem_req      => bc_mem_req,
        mem_resp     => bc_mem_resp,
        bram_req     => open,
        bram_resp    => bram_resp,
        io_busy      => open,
        io_req       => open,
        io_resp      => c_io_resp_init );

    i_arb: entity work.mem_bus_arbiter_pri_32
    generic map (
        g_registered => false,
        g_ports      => 3 )
    port map (
        clock        => clock,
        reset        => reset,
        reqs(0)      => dma_req,
        reqs(1)      => bc_mem_req,
        reqs(2)      => fill_req,
        resps(0)     => dma_resp,
        resps(1)     => bc_mem_resp,
        resps(2)     => fill_resp,
        req          => mem_req,
        resp         => mem_resp );

    i_snoop: entity work.mem_write_snoop
    generic map (
        g_own_tag    => X"21" )
    port map (
        clock        => clock,
        reset        => reset,
        req          => mem_req,
        resp         => mem_resp,
        inv_valid    => snoop_valid,
        inv_addr     => snoop_addr );

    inv_valid <= snoop_valid when g_snoop else '0';
    inv_addr  <= snoop_addr;

    -- rack is combinational, as in the DDR controllers
    mem_resp.rack     <= mem_req.request and accept_ok;
    mem_resp.rack_tag <= mem_req.tag when mem_req.request = '1' and accept_ok = '1' else X"00";

    process(clock)
        constant c_depth : natural := 64;
        variable s1, s2  : positive := 5;
        variable r, t    : real;
        variable now_c   : natural := 0;

        -- memory and read queue
        variable mem     : t_word_array(0 to c_words-1);
        variable q_tag   : t_word_array(0 to c_depth-1);
        variable q_data  : t_word_array(0 to c_depth-1);
        variable q_due   : t_nat_array(0 to c_depth-1);
        variable wr, rd, cnt, last : natural := 0;
        variable w       : natural;
        variable nv      : std_logic_vector(31 downto 0);

        -- history of the DMA words: value k started at cycle h_tim(w, k)
        variable h_val   : t_hval_array;
        variable h_tim   : t_htim_array;
        variable h_cur   : t_nat_array(0 to c_words-1);

        -- CPU model
        variable cpu_mem : t_word_array(0 to c_words-1);
        variable o_busy  : boolean := false;    -- a request was accepted, its response is due
        variable o_load  : boolean;
        variable o_word  : natural;
        variable o_time  : natural;
        variable loads   : natural := 0;
        variable stores  : natural := 0;
        variable older   : natural := 0;
        variable errors  : natural := 0;
        variable fills   : natural := 0;
        variable dmas    : natural := 0;
        variable ok      : boolean;
        variable last_load : natural := 0;
        variable k, e    : natural;
        variable sel     : std_logic_vector(3 downto 0);
        variable fill_at : unsigned(25 downto 0) := (others => '0');

        impure function pick_word(owner : natural) return natural is
            variable x : natural;
        begin
            uniform(s1, s2, r);
            uniform(s1, s2, t);
            if r < 0.4 then
                x := integer(t * real(c_hot - 1));
            else
                x := integer(t * real(c_words - 1));
            end if;
            return (x - (x mod 2)) + owner;
        end function;

        procedure write_mem(word : natural; data : std_logic_vector; be : std_logic_vector) is
        begin
            nv := mem(word);
            for i in 0 to 3 loop
                if be(i) = '1' then
                    nv(8*i+7 downto 8*i) := data(8*i+7 downto 8*i);
                end if;
            end loop;
            if word mod 2 = 0 then
                h_cur(word) := (h_cur(word) + 1) mod c_hist;
                h_val(word, h_cur(word)) := nv;
                h_tim(word, h_cur(word)) := now_c;
            end if;
            mem(word) := nv;
        end procedure;
    begin
        if rising_edge(clock) then
            now_c := now_c + 1;
            assert now_c < last_load + 10000 report "no progress" severity failure;
            if reset = '1' then
                for i in 0 to c_words-1 loop
                    mem(i) := X"A500" & std_logic_vector(to_unsigned(i, 16));
                    cpu_mem(i) := mem(i);
                    h_cur(i) := 0;
                    for j in 0 to c_hist-1 loop
                        h_val(i, j) := mem(i);
                        h_tim(i, j) := 0;
                    end loop;
                end loop;
            else
                ---------------- memory ----------------
                if mem_resp.rack = '1' then
                    w := to_integer(mem_req.address(13 downto 2));
                    assert unsigned(mem_req.address(25 downto 14)) = 0 report "address out of range" severity failure;
                    if mem_req.read_writen = '0' then
                        write_mem(w, mem_req.data, mem_req.byte_en);
                    else
                        if mem_req.tag = X"21" then
                            fills := fills + 1;
                        end if;
                        q_tag(wr)(7 downto 0) := mem_req.tag;
                        q_data(wr) := mem(w);
                        uniform(s1, s2, r);
                        if now_c + 6 + integer(r * 10.0) > last then
                            last := now_c + 6 + integer(r * 10.0);
                        else
                            last := last + 1;
                        end if;
                        q_due(wr) := last;
                        wr := (wr + 1) mod c_depth;
                        cnt := cnt + 1;
                        assert cnt < c_depth report "memory model overflow" severity failure;
                    end if;
                end if;
                mem_resp.dack_tag <= X"00";
                if cnt > 0 and q_due(rd) <= now_c then
                    mem_resp.dack_tag <= q_tag(rd)(7 downto 0);
                    mem_resp.data     <= q_data(rd);
                    rd := (rd + 1) mod c_depth;
                    cnt := cnt - 1;
                end if;
                uniform(s1, s2, r);
                if r < 0.7 then accept_ok <= '1'; else accept_ok <= '0'; end if;

                ---------------- DMA master ----------------
                if fill_req.request = '1' then
                    fill_at := fill_req.address;
                end if;
                if dma_resp.rack = '1' and dma_resp.rack_tag = c_tag_dma then
                    dma_req.request <= '0';
                    dmas := dmas + 1;
                elsif dma_req.request = '0' then
                    uniform(s1, s2, r);
                    if r < g_dma_rate then
                        uniform(s1, s2, t);
                        if t < 0.8 then sel := "1111"; else sel := std_logic_vector(to_unsigned(integer(t * 70.0) mod 15 + 1, 4)); end if;
                        dma_req.tag         <= c_tag_dma;
                        dma_req.request     <= '1';
                        dma_req.read_writen <= '0';
                        dma_req.address     <= to_unsigned(pick_word(0) * 4, 26);
                        uniform(s1, s2, r);
                        if r < g_chase then -- an even word in the line of the last fill
                            uniform(s1, s2, t);
                            dma_req.address <= fill_at(25 downto 5) & to_unsigned(integer(t * 3.0) * 2, 3) & "00";
                        end if;
                        dma_req.byte_en     <= sel;
                        dma_req.data        <= std_logic_vector(to_unsigned(dmas mod 65536, 16)) & std_logic_vector(to_unsigned(now_c mod 65536, 16));
                    end if;
                end if;

                ---------------- CPU ----------------
                if cpu_resp.ena_i = '1' then
                    if o_busy then -- response of the request accepted earlier
                        if o_load then
                            loads := loads + 1;
                            last_load := now_c;
                            if o_word mod 2 = 1 then
                                ok := cpu_resp.dat_i = cpu_mem(o_word);
                            else
                                -- value k held from h_tim(k) until the next value started
                                ok := cpu_resp.dat_i = h_val(o_word, h_cur(o_word));
                                e := h_tim(o_word, h_cur(o_word));
                                for j in 1 to c_hist-1 loop
                                    k := (h_cur(o_word) + c_hist - j) mod c_hist;
                                    if not ok and e + c_slack >= o_time and cpu_resp.dat_i = h_val(o_word, k) then
                                        ok := true;
                                        older := older + 1;
                                    end if;
                                    e := h_tim(o_word, k);
                                end loop;
                            end if;
                            if not ok then
                                errors := errors + 1;
                                if errors <= 10 then
                                    report "load of word " & integer'image(o_word) & " returned " &
                                           to_hstring(cpu_resp.dat_i) & ", memory holds " &
                                           to_hstring(mem(o_word)) severity error;
                                end if;
                            end if;
                        end if;
                        o_busy := false;
                    end if;
                    if cpu_req.ena_o = '1' then -- accepted now
                        o_busy := true;
                        o_load := cpu_req.we_o = '0';
                        o_word := to_integer(unsigned(cpu_req.adr_o(13 downto 2)));
                        o_time := now_c;
                        if cpu_req.we_o = '1' then
                            stores := stores + 1;
                            for i in 0 to 3 loop
                                if cpu_req.sel_o(i) = '1' then
                                    cpu_mem(o_word)(8*i+7 downto 8*i) := cpu_req.dat_o(8*i+7 downto 8*i);
                                end if;
                            end loop;
                        end if;
                    end if;
                    -- next request, or a gap
                    cpu_req.ena_o <= '0';
                    uniform(s1, s2, r);
                    if r < 0.75 and loads < g_loads then
                        uniform(s1, s2, t);
                        cpu_req.ena_o <= '1';
                        if t < 0.25 then -- store to a CPU word
                            uniform(s1, s2, r);
                            if r < 0.7 then sel := "1111"; else sel := std_logic_vector(to_unsigned(integer(r * 70.0) mod 15 + 1, 4)); end if;
                            cpu_req.we_o  <= '1';
                            cpu_req.sel_o <= sel;
                            cpu_req.adr_o <= std_logic_vector(to_unsigned(pick_word(1) * 4, 32));
                            cpu_req.dat_o <= X"C0" & std_logic_vector(to_unsigned(now_c mod 16777216, 24));
                        else -- load from either kind of word
                            cpu_req.we_o  <= '0';
                            cpu_req.sel_o <= "1111";
                            uniform(s1, s2, r);
                            cpu_req.adr_o <= std_logic_vector(to_unsigned(pick_word(integer(r)) * 4, 32));
                        end if;
                    end if;
                    if loads >= g_loads and not o_busy then
                        report "loads " & integer'image(loads) & ", stores " & integer'image(stores) &
                               ", DMA writes " & integer'image(dmas) & ", fill beats " & integer'image(fills) &
                               ", older values " & integer'image(older) & ", errors " & integer'image(errors);
                        if errors = 0 then
                            report "PASS";
                        else
                            report "FAIL" severity error;
                        end if;
                        done <= true;
                    end if;
                end if;
            end if;
        end if;
    end process;
end architecture;
