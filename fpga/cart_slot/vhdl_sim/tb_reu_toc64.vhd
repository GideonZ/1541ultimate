--------------------------------------------------------------------------------
-- Copies from the REU to the C64 around the pauses for the VIC, cycle by cycle.
--
-- A 17xx, as the pictures of VICE's reutiming2 (c, c2, d, d2) and badoublewrite
-- show it, stops after one more write when BA goes low. In the first cycle with
-- BA low, two bytes are special:
-- * The first one of the transfer is written, and once more after the pause.
-- * The last one is not written there, but only after the pause.
--
-- The REU, the bus master and the slot timing are the real ones.
--------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

library std;

library work;
use work.dma_bus_pkg.all;
use work.mem_bus_pkg.all;
use work.slot_bus_pkg.all;

entity tb_reu_toc64 is
end entity;

architecture test of tb_reu_toc64 is
    constant c_tag      : std_logic_vector(7 downto 0) := X"10";
    constant c_length   : natural := 16;

    signal clock        : std_logic := '0';
    signal reset        : std_logic := '1';
    signal finished     : boolean := false;

    signal phi2         : std_logic := '0';
    signal slot_req     : t_slot_req := c_slot_req_init;
    signal slot_resp    : t_slot_resp;
    signal mem_req      : t_mem_req;
    signal mem_resp     : t_mem_resp := c_mem_resp_init;
    signal dma_req      : t_dma_req;
    signal dma_resp     : t_dma_resp;
    signal dma_reqs     : t_dma_req_array(0 to 2) := (others => c_dma_req_init);
    signal dma_resps    : t_dma_resp_array(0 to 2);
    signal reu_dma_n    : std_logic;
    signal dma_n        : std_logic;

    signal phi2_tick    : std_logic;
    signal phi2_recovered : std_logic;
    signal dma_data_out : std_logic;
    signal vic_cycle    : std_logic;
    signal prepare_dma  : std_logic;
    signal do_sample_addr : std_logic;
    signal do_io_event  : std_logic;

    signal address_out  : std_logic_vector(15 downto 0);
    signal data_in      : std_logic_vector(7 downto 0) := X"42";

    -- the byte of the REU, counted from the start of the transfer, that differs from the C64's
    signal differs_at   : integer := -1;
    signal differs_too  : integer := -1;
    signal write_ff00   : std_logic := '0';
    signal taken        : natural := 0;
    signal mem_pipe     : std_logic_vector(3 downto 0) := (others => '0');
    signal mem_busy     : std_logic := '0';
    signal ba           : std_logic := '1';
    signal ba_low       : std_logic;
    signal swap_decide  : std_logic;
    signal ba_low_end   : std_logic;
    signal dma_force    : std_logic;
    signal dma_first    : std_logic;
    signal dma_last     : std_logic;
    signal cyc          : integer := 0;
    signal low_from     : integer := -1;
    signal low_to       : integer := -1;
    signal log_from     : integer := -1;
    signal rwn_tri      : std_logic;
    signal data_tri     : std_logic;
    signal data_out     : std_logic_vector(7 downto 0);
    type t_log is array(0 to 255) of integer;
    signal bus_log      : t_log := (others => -1);
    signal rwn_out      : std_logic;
begin
    clock <= not clock after 10 ns when not finished;

    -- 51 clocks to a cycle: 980 kHz
    process
    begin
        while not finished loop
            phi2 <= '1'; wait for 500 ns;
            phi2 <= '0'; wait for 520 ns;
        end loop;
        wait;
    end process;

    i_timing: entity work.slot_timing
    generic map (
        g_frequency     => 50_000_000 )
    port map (
        clock           => clock,
        reset           => reset,
        PHI2            => phi2,
        BA              => ba,
        serve_vic       => '0',
        serve_enable    => '0',
        serve_inhibit   => '0',
        timing_phi2     => "1001",
        timing_phi1     => "1001",
        edge_recover    => '1',
        allow_serve     => open,
        phi2_tick       => phi2_tick,
        phi2_fall       => open,
        phi2_recovered  => phi2_recovered,
        dma_data_out    => dma_data_out,
        clock_det       => open,
        vic_cycle       => vic_cycle,
        ba_low          => ba_low,
        ba_low_end      => ba_low_end,
        prepare_dma     => prepare_dma,
        swap_decide     => swap_decide,
        refr_inhibit    => open,
        reqs_inhibit    => open,
        clear_inhibit   => '0',
        do_sample_addr  => do_sample_addr,
        do_sample_io    => open,
        do_io_event     => do_io_event );

    i_master: entity work.slot_master_v4
    port map (
        clock           => clock,
        reset           => reset,
        DMAn            => dma_n,
        BA              => ba,
        RWn_in          => '1',
        RWn_out         => rwn_out,
        RWn_tri         => rwn_tri,
        ADDRESS_out     => address_out,
        ADDRESS_tri_h   => open,
        ADDRESS_tri_l   => open,
        DATA_in         => data_in,
        DATA_out        => data_out,
        DATA_tri        => data_tri,
        vic_cycle       => vic_cycle,
        ba_low          => ba_low,
        dma_force       => dma_force,
        dma_first       => dma_first,
        dma_last        => dma_last,
        dma_data_out    => dma_data_out,
        phi2_recovered  => phi2_recovered,
        phi2_tick       => phi2_tick,
        prepare_dma     => prepare_dma,
        do_sample_addr  => do_sample_addr,
        do_io_event     => do_io_event,
        reu_dma_n       => reu_dma_n,
        cmd_if_freeze   => '0',
        dma_req         => dma_req,
        dma_resp        => dma_resp,
        stop_cond       => "00",
        c64_stop        => '0',
        c64_stopped     => open );

    i_reu: entity work.reu
    generic map (
        g_ram_tag       => c_tag,
        g_extended      => false,
        g_no_dma_delay  => false )
    port map (
        clock           => clock,
        reset           => reset,
        slot_req        => slot_req,
        slot_resp       => slot_resp,
        write_ff00      => write_ff00,
        phi2_tick       => do_io_event,
        ba              => ba,
        ba_low          => ba_low,
        ba_low_end      => ba_low_end,
        swap_decide     => swap_decide,
        dma_force       => dma_force,
        dma_first       => dma_first,
        dma_last        => dma_last,
        reu_dma_n       => reu_dma_n,
        size_ctrl       => "111",
        enable          => '1',
        inhibit         => '0',
        mem_req         => mem_req,
        mem_resp        => mem_resp,
        dma_req         => dma_reqs(1),
        dma_resp        => dma_resps(1) );

    -- as in the slot server, where the REU is the second of three
    i_dma_arb: entity work.dma_bus_arbiter_pri
    generic map (
        g_ports     => 3 )
    port map (
        clock       => clock,
        reset       => reset,
        reqs        => dma_reqs,
        resps       => dma_resps,
        req         => dma_req,
        resp        => dma_resp );

    -- The REU holds the same, but for the one byte that is to differ. It
    -- acknowledges a request at once and has the data three clocks later.
    process(clock)
    begin
        if rising_edge(clock) then
            mem_resp.rack     <= '0';
            mem_resp.rack_tag <= X"00";
            mem_resp.dack_tag <= X"00";
            mem_pipe <= mem_pipe(2 downto 0) & '0';
            if mem_req.request = '1' and mem_busy = '0' then
                mem_resp.rack     <= '1';
                mem_resp.rack_tag <= c_tag;
                mem_busy          <= '1';
                if mem_req.read_writen = '1' then
                    mem_pipe(0) <= '1';
                    if (differs_at >= 0 and to_integer(mem_req.address(7 downto 0)) = differs_at) or
                       (differs_too >= 0 and to_integer(mem_req.address(7 downto 0)) = differs_too) then
                        mem_resp.data <= X"EE";
                    else
                        mem_resp.data <= std_logic_vector(mem_req.address(7 downto 0));
                    end if;
                end if;
            elsif mem_req.request = '0' then
                mem_busy <= '0';
            end if;
            if mem_pipe(3) = '1' then
                mem_resp.dack_tag <= c_tag;
            end if;
        end if;
    end process;

    process
    begin
        wait until falling_edge(phi2);
        wait for 100 ns;
        cyc <= cyc + 1;
        if cyc + 1 >= low_from and cyc + 1 < low_to then ba <= '0'; else ba <= '1'; end if;
    end process;

    -- What a cycle writes: a byte, -1 for nothing, -2 for something wrong
    process
        variable v : integer;
    begin
        wait until rising_edge(phi2);
        wait for 490 ns;
        v := -1;
        if rwn_tri = '1' and rwn_out = '0' then
            v := -2;
            if dma_n = '0' and data_tri = '1' and address_out = X"D020" then
                v := to_integer(unsigned(data_out));
            end if;
        end if;
        if cyc >= log_from and cyc < log_from + 256 then bus_log(cyc - log_from) <= v; end if;
    end process;

    p_test: process
        procedure io_write(reg : natural; data : std_logic_vector(7 downto 0)) is
        begin
            wait until rising_edge(phi2);
            slot_req.io_address <= to_unsigned(16#DF00# + reg, 16);
            slot_req.data       <= data;
            wait until do_io_event = '1';
            slot_req.io_write   <= '1';
            wait until do_io_event = '0';
            slot_req.io_write   <= '0';
        end procedure;
        variable expected : t_log;
        variable t, start, bad, cases, failed : integer := 0;
        type t_pauses is array(0 to 3) of integer;
        constant c_pauses : t_pauses := (5, 11, 43, 60);

        impure function low(at : integer) return boolean is
        begin
            return at >= low_from - start and at < low_to - start;
        end function;
    begin
        wait for 3 us; reset <= '0'; wait for 10 us;
        for p in c_pauses'range loop
            for n in 1 to 9 loop
                for off in -4 to n + 2 loop
                    io_write(2, X"20"); io_write(3, X"D0"); io_write(4, X"00"); io_write(5, X"00"); io_write(6, X"00");
                    io_write(7, std_logic_vector(to_unsigned(n, 8))); io_write(8, X"00"); io_write(10, X"80");
                    wait until rising_edge(phi2);
                    start    := cyc + 9;
                    log_from <= start;
                    low_from <= start + off;
                    low_to   <= start + off + c_pauses(p);
                    while cyc < start - 2 loop wait until rising_edge(phi2); end loop;
                    io_write(1, X"91"); -- in the cycle before 'start'
                    while cyc < start + 100 loop wait until rising_edge(phi2); end loop;

                    expected := (others => -1);
                    t := 0;
                    for i in 0 to n - 1 loop
                        if low(t) then
                            if i = 0 and not low(t - 1) then
                                expected(t) := 0;
                            end if;
                            if i = 0 or i = n - 1 or low(t - 1) then
                                while low(t) loop t := t + 1; end loop;
                            end if;
                        end if;
                        expected(t) := i;
                        t := t + 1;
                    end loop;
                    bad := 0;
                    for i in 0 to 90 loop
                        if bus_log(i) /= expected(i) then
                            if bad = 0 then
                                report integer'image(n) & " bytes, BA low from " & integer'image(off) & " for " & integer'image(c_pauses(p)) &
                                    ": cycle " & integer'image(i) & " has " & integer'image(bus_log(i)) & ", expected " & integer'image(expected(i)) severity error;
                            end if;
                            bad := bad + 1;
                        end if;
                    end loop;
                    cases := cases + 1;
                    if bad /= 0 then failed := failed + 1; end if;
                end loop;
            end loop;
        end loop;
        assert failed = 0 report "tb_reu_toc64: FAILED" severity failure;
        report "tb_reu_toc64: passed, " & integer'image(cases) & " cases";
        finished <= true;
        wait;
    end process;
end architecture;
