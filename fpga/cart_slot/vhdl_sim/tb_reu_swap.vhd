--------------------------------------------------------------------------------
-- Swaps of the REU around the pauses for the VIC, against tables from real units.
--
-- make_reu_swap_cases.py makes the input from the tables of VICE's reutiming2 (e4, e5
-- and e6): in which cycles BA is low, and what the REU reads. The byte at $DC04 counts
-- down once a cycle, as the timer does, so it shows the cycle of every read.
-- Four short swaps, whose last read falls in the first cycle with BA low, check when
-- the CPU has the bus again (0 in the input: not checked).
--
-- The REU, the bus master and the slot timing are the real ones.
--------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

library std;
use std.textio.all;

library work;
use work.dma_bus_pkg.all;
use work.mem_bus_pkg.all;
use work.slot_bus_pkg.all;

entity tb_reu_swap is
    generic ( g_file : string := "cases.txt" );
end entity;

architecture test of tb_reu_swap is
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
    signal swap_decide  : std_logic;
    signal ba_low_end   : std_logic;
    signal dma_force    : std_logic;
    signal dma_first    : std_logic;
    signal dma_last     : std_logic;
    signal clear        : std_logic := '0';
    signal cyc          : integer := -1;    -- cycles since the first one of the transfer
    signal first        : natural := 0;
    type t_bytes is array(0 to 8191) of integer;
    type t_flags is array(0 to 32767) of std_logic;
    signal stored       : t_bytes := (others => -1);
    signal ba_of        : t_flags := (others => '1');
    signal late         : t_flags := (others => '0');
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
        RWn_tri         => open,
        ADDRESS_out     => address_out,
        ADDRESS_tri_h   => open,
        ADDRESS_tri_l   => open,
        DATA_in         => data_in,
        DATA_out        => open,
        DATA_tri        => open,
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

    -- The C64 holds the low byte of the address in every cell.
    data_in <= X"42" when ba = '0' else std_logic_vector(to_unsigned((first - cyc) mod 256, 8)) when cyc >= 0 else X"00";

    -- The REU holds the same, but for the one byte that is to differ. It
    -- acknowledges a request at once and has the data three clocks later.
    process(clock)
    begin
        if rising_edge(clock) then
            mem_resp.rack     <= '0';
            mem_resp.rack_tag <= X"00";
            mem_resp.dack_tag <= X"00";
            mem_pipe <= mem_pipe(2 downto 0) & '0';
            if mem_req.request = '1' and mem_busy = '0' and mem_req.read_writen = '0' then
                stored(to_integer(mem_req.address(12 downto 0))) <= to_integer(unsigned(mem_req.data));
            end if;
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

    process
    begin
        wait until rising_edge(phi2);
        if dma_n = '0' and cyc < 0 then cyc <= 0; end if;
        if cyc >= 0 then
            if late(cyc) = '1' then wait for 60 ns; ba <= '0'; end if;
        end if;
        wait until falling_edge(phi2);
        wait for 100 ns;
        if clear = '1' then cyc <= -1; ba <= '1';
        elsif cyc >= 0 then cyc <= cyc + 1; ba <= ba_of(cyc + 1); end if;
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
        file f          : text open read_mode is g_file;
        variable l      : line;
        variable n, f0, e, len, v, bad, ended, writes : integer;
        variable c      : character;
        variable k, failed : natural := 0;
        variable lens   : std_logic_vector(15 downto 0);
    begin
        wait for 3 us; reset <= '0'; wait for 10 us;
        while not endfile(f) loop
            readline(f, l); read(l, n); read(l, f0); read(l, e); read(l, len);
            first <= f0;
            readline(f, l);
            for i in 0 to len - 1 loop read(l, c); if c = '2' then late(i) <= '1'; else late(i) <= '0'; end if; if c = '0' then ba_of(i) <= '0'; else ba_of(i) <= '1'; end if; end loop;
            clear <= '1'; wait for 3 us; clear <= '0';
            lens := std_logic_vector(to_unsigned(n, 16));
            io_write(2, X"04"); io_write(3, X"DC"); io_write(4, X"00"); io_write(5, X"00"); io_write(6, X"00");
            io_write(7, lens(7 downto 0)); io_write(8, lens(15 downto 8)); io_write(10, X"80");
            io_write(1, X"92");
            wait until dma_n = '0';
            writes := 0;
            loop
                wait until rising_edge(phi2); wait for 490 ns;
                if dma_n = '0' and rwn_out = '0' then writes := writes + 1; end if;
                exit when dma_n = '1' and ba = '1';
            end loop;
            ended := cyc;
            readline(f, l); bad := 0;
            for i in 0 to n - 1 loop
                read(l, v);
                if stored(i) /= v then
                    if bad = 0 then report "case " & integer'image(k) & " byte " & integer'image(i) & ": " & integer'image(stored(i)) & ", expected " & integer'image(v) severity warning; end if;
                    bad := bad + 1;
                end if;
            end loop;
            if bad /= 0 or writes /= n or (e /= 0 and ended /= e) then
                failed := failed + 1;
                report "case " & integer'image(k) & ": wrong " & integer'image(bad) & " of " & integer'image(n) & ", writes " & integer'image(writes) & ", the CPU is back in cycle " & integer'image(ended) & ", expected " & integer'image(e) severity error;
            end if;
            k := k + 1;
        end loop;
        assert k = 7 and failed = 0 report "tb_reu_swap: FAILED" severity failure;
        report "tb_reu_swap: passed, " & integer'image(k) & " swaps as on a real 17xx";
        finished <= true;
        wait;
    end process;
end architecture;
