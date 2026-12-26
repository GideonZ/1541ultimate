--------------------------------------------------------------------------------
-- When does the REU pause for the VIC?
--
-- BA goes low again and again for different times while the REU copies to the C64,
-- to the REU, and swaps. A 17xx stops after a read as soon as BA is low; after a
-- write it does one more access first. Checked in every cycle: no access where a 17xx
-- waits, and that one access after a write is there.
--
-- The REU, the bus master and the slot timing are the real ones.
--------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

library work;
use work.dma_bus_pkg.all;
use work.mem_bus_pkg.all;
use work.slot_bus_pkg.all;

entity tb_reu_ba is
end entity;

architecture test of tb_reu_ba is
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
    signal data_in      : std_logic_vector(7 downto 0);

    -- the byte of the REU, counted from the start of the transfer, that differs from the C64's
    signal differs_at   : integer := -1;
    signal differs_too  : integer := -1;
    signal write_ff00   : std_logic := '0';
    signal taken        : natural := 0;
    signal mem_pipe     : std_logic_vector(3 downto 0) := (others => '0');
    signal mem_busy     : std_logic := '0';
    signal ba           : std_logic := '1';
    signal ba_low       : std_logic;
    signal rwn_out      : std_logic;
    signal mode_s       : std_logic_vector(1 downto 0) := "00";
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
        prepare_dma     => prepare_dma,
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
        RWn_tri         => open,
        ADDRESS_out     => address_out,
        ADDRESS_tri_h   => open,
        ADDRESS_tri_l   => open,
        DATA_in         => data_in,
        DATA_out        => open,
        DATA_tri        => open,
        vic_cycle       => vic_cycle,
        ba_low          => ba_low,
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

    -- The C64 holds the low byte of the address in every cell.
    data_in <= address_out(7 downto 0);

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

    process(phi2)
    begin
        if rising_edge(phi2) and dma_n = '0' then
            taken <= taken + 1;
        end if;
    end process;

    -- BA: high for 5 to 11 cycles, low for 4 to 6, changing 150 ns after PHI2 falls
    process
        variable hi, lo : natural := 0;
    begin
        while not finished loop
            for i in 1 to 5 + (hi mod 7) loop wait until falling_edge(phi2); end loop;
            wait for 150 ns; ba <= '0';
            for i in 1 to 4 + (lo mod 3) loop wait until falling_edge(phi2); end loop;
            wait for 150 ns; ba <= '1';
            hi := hi + 3; lo := lo + 1;
        end loop;
        wait;
    end process;

    -- every cycle: what is on the bus, against the rule
    process
        variable prev_w, prev_ba, now_ba, act_r, act_w, allowed, want_w, late : boolean := false;
        variable n, bad, lowacc : natural := 0;
    begin
        loop
            exit when finished;
            wait until rising_edge(phi2) or finished;
            exit when finished;
            wait for 5 ns;
            now_ba := ba = '1';
            allowed := now_ba or (prev_ba and prev_w);
            wait for 480 ns;
            act_w := dma_n = '0' and rwn_out = '0';
            act_r := false;
            late  := dma_n = '0';
            for i in 1 to 12 loop
                exit when finished;
                wait until rising_edge(clock) or finished;
                if dma_resps(1).dack = '1' then act_r := true; end if;
            end loop;
            if act_r or act_w then
                n := n + 1;
                if not now_ba and prev_ba then lowacc := lowacc + 1; end if;
                if not allowed then bad := bad + 1; report "access where a 17xx waits" severity error; end if;
            elsif late and allowed and prev_w then
                bad := bad + 1; report "no access right after a write" severity error;
            end if;
            prev_w := act_w; prev_ba := now_ba;
        end loop;
        assert bad = 0 and lowacc > 0 report "tb_reu_ba: FAILED" severity failure;
        report "tb_reu_ba: passed, " & integer'image(n) & " accesses, " & integer'image(lowacc) & " in the first cycle with BA low";
        wait;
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
        variable t0 : natural;
    begin
        wait for 3 us; reset <= '0'; wait for 10 us;
        for m in 0 to 2 loop
            io_write(2, X"00"); io_write(3, X"10"); io_write(4, X"00"); io_write(5, X"00"); io_write(6, X"00");
            io_write(7, X"C8"); io_write(8, X"00");
            t0 := taken;
            io_write(1, "100100" & std_logic_vector(to_unsigned(m, 2)));
            wait until dma_n = '0';
            wait until dma_n = '1' for 2 ms;
            assert dma_n = '1' report "DMA hangs" severity error;
            report "mode " & integer'image(m) & ": 200 bytes in " & integer'image(taken - t0) & " cycles";
        end loop;
        finished <= true;
        wait;
    end process;
end architecture;
