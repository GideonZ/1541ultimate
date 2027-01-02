--------------------------------------------------------------------------------
-- Who drives the bus in the three cycles after BA has gone low?
--
-- While the C64 is stopped, DMA is low and the CPU is off the bus. In every
-- PHI2 half that is not the VIC's, the address lines and R/W are then driven by
-- the cartridge and by nobody else. That includes the three cycles after BA has
-- gone low: the VIC takes the PHI2 half only from the fourth one on.
--
-- The slot timing and the bus master are the real ones. The C64 is reduced to
-- PHI2 and BA: a bad line in every raster line, BA low in cycles 12 to 54, the
-- VIC on the bus in cycles 15 to 54. A requester keeps the bus master busy with
-- writes to $DC00 and reads from $DC01, as the keyboard scan of the menu does.
--
-- Checked in each of three clock shapes, with and without PHI2 edge recovery:
--   * no PHI2 half of the CPU is left undriven
--   * the cartridge drives nothing while the VIC has the bus
--   * DMA writes take place in the first cycle after BA has gone low, never
--     later; a write that waits there shows on the bus as a read
--   * R/W does not change within a half cycle that the cartridge drives
--   * a read finds the I/O chip: the PLA selects I/O for a read only while BA is high
--------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

library work;
use work.dma_bus_pkg.all;

entity slot_ba_low_cycles_run is
generic (
    g_name          : string;
    g_edge_recover  : std_logic;
    g_phi2_high     : time;
    g_phi2_low      : time );
port (
    done            : out boolean;
    errors          : out natural );
end entity;

architecture test of slot_ba_low_cycles_run is
    constant c_cycles_per_line  : natural := 63;
    constant c_first_ba_low     : natural := 12;
    constant c_first_vic        : natural := 15;
    constant c_last_vic         : natural := 54;
    constant c_lines            : natural := 60;
    constant c_settle_lines     : natural := 2;
    constant c_write_addr       : unsigned(15 downto 0) := X"DC00";
    constant c_read_addr        : unsigned(15 downto 0) := X"DC01";
    constant c_io_value         : std_logic_vector(7 downto 0) := X"5A"; -- what is in $DC01

    type t_cycle_counts is array(0 to c_cycles_per_line-1) of natural;

    signal clock            : std_logic := '0';
    signal reset            : std_logic := '1';
    signal finished         : boolean := false;

    signal phi2             : std_logic := '0';
    signal ba               : std_logic := '1';
    signal cycle            : natural range 0 to c_cycles_per_line-1 := 0;
    signal line             : natural := 0;

    signal phi2_tick        : std_logic;
    signal phi2_recovered   : std_logic;
    signal dma_data_out     : std_logic;
    signal vic_cycle        : std_logic;
    signal prepare_dma      : std_logic;
    signal do_sample_addr   : std_logic;
    signal do_sample_io     : std_logic;
    signal do_io_event      : std_logic;

    signal dma_n            : std_logic;
    signal rwn_out          : std_logic;
    signal rwn_tri          : std_logic;
    signal address_out      : std_logic_vector(15 downto 0);
    signal address_tri_h    : std_logic;
    signal address_tri_l    : std_logic;
    signal data_tri         : std_logic;
    signal data_in          : std_logic_vector(7 downto 0);

    signal dma_req          : t_dma_req := c_dma_req_init;
    signal dma_resp         : t_dma_resp;
    signal lfsr             : std_logic_vector(15 downto 0) := X"ACE1";
begin
    clock <= not clock after 10 ns when not finished;
    reset <= '1', '0' after 100 ns;

    -- A cycle is the VIC's half (PHI2 low) followed by the CPU's half (PHI2 high).
    -- BA changes 100 ns into the cycle.
    process
    begin
        for l in 0 to c_lines-1 loop
            line <= l;
            for c in 0 to c_cycles_per_line-1 loop
                cycle <= c;
                phi2  <= '0';
                if c >= c_first_ba_low and c <= c_last_vic then
                    ba <= '0' after 100 ns;
                else
                    ba <= '1' after 100 ns;
                end if;
                wait for g_phi2_low;
                phi2  <= '1';
                wait for g_phi2_high;
            end loop;
        end loop;
        finished <= true;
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
        timing_phi2     => "0101",
        timing_phi1     => "0101",
        edge_recover    => g_edge_recover,
        allow_serve     => open,
        phi2_tick       => phi2_tick,
        phi2_fall       => open,
        phi2_recovered  => phi2_recovered,
        dma_data_out    => dma_data_out,
        clock_det       => open,
        vic_cycle       => vic_cycle,
        prepare_dma     => prepare_dma,
        refr_inhibit    => open,
        reqs_inhibit    => open,
        clear_inhibit   => '0',
        do_sample_addr  => do_sample_addr,
        do_sample_io    => do_sample_io,
        do_io_event     => do_io_event );

    i_master: entity work.slot_master_v4
    generic map (
        g_start_in_stopped_state => true )
    port map (
        clock           => clock,
        reset           => reset,
        DMAn            => dma_n,
        BA              => ba,
        RWn_in          => '1',
        RWn_out         => rwn_out,
        RWn_tri         => rwn_tri,
        ADDRESS_out     => address_out,
        ADDRESS_tri_h   => address_tri_h,
        ADDRESS_tri_l   => address_tri_l,
        DATA_in         => data_in,
        DATA_out        => open,
        DATA_tri        => data_tri,
        vic_cycle       => vic_cycle,
        dma_data_out    => dma_data_out,
        phi2_recovered  => phi2_recovered,
        phi2_tick       => phi2_tick,
        prepare_dma     => prepare_dma,
        do_sample_addr  => do_sample_addr,
        do_sample_io    => do_sample_io,
        do_io_event     => do_io_event,
        reu_dma_n       => '1',
        cmd_if_freeze   => '0',
        dma_req         => dma_req,
        dma_resp        => dma_resp,
        stop_cond       => "00",
        c64_stop        => '1',
        c64_stopped     => open );

    -- The PLA: a read finds $DC01 while BA is high, and the RAM below it while BA is low
    data_in <= c_io_value when phi2 = '1' and ba = '1' and address_tri_l = '1' and rwn_out = '1' and
                               unsigned(address_out) = c_read_addr else X"FF";

    -- The requester always has an access waiting: three writes in four, in an order
    -- that differs from line to line.
    process(clock)
        variable v_next : std_logic_vector(15 downto 0);
    begin
        if rising_edge(clock) then
            if reset = '1' then
                dma_req             <= c_dma_req_init;
                dma_req.request     <= '1';
                dma_req.read_writen <= '0';
                dma_req.address     <= c_write_addr;
                dma_req.data        <= X"7F";
            elsif dma_resp.rack = '1' then
                v_next := lfsr(14 downto 0) & (lfsr(15) xor lfsr(13) xor lfsr(12) xor lfsr(10));
                lfsr   <= v_next;
                if v_next(1 downto 0) = "00" then
                    dma_req.read_writen <= '1';
                    dma_req.address     <= c_read_addr;
                else
                    dma_req.read_writen <= '0';
                    dma_req.address     <= c_write_addr;
                end if;
                dma_req.data <= v_next(15 downto 8);
            end if;
        end if;
    end process;

    process(clock)
        variable v_since_fall   : natural := 0; -- clocks since the cycle began
        variable v_since_rise   : natural := 0; -- clocks since PHI2 went high
        variable v_phi2_d       : std_logic := '0';
        variable v_cpu_half     : boolean;
        variable v_vic_cycle    : boolean;
        variable v_drives       : boolean;
        variable v_undriven_now : boolean := false;
        variable v_vic_hit_now  : boolean := false;
        variable v_write_now    : boolean := false;
        variable v_as_read_now  : boolean := false;
        variable v_rw_seen      : boolean := false;
        variable v_rw_value     : std_logic := '1';
        variable v_rw_glitch_now: boolean := false;
        variable v_cycle        : natural range 0 to c_cycles_per_line-1 := 0;

        variable v_undriven     : t_cycle_counts := (others => 0);
        variable v_vic_hits     : t_cycle_counts := (others => 0);
        variable v_writes       : t_cycle_counts := (others => 0);
        variable v_rw_glitches  : natural := 0;
        variable v_reads        : natural := 0;
        variable v_missed_io    : natural := 0;
        variable v_as_read      : natural := 0;
        variable v_errors       : natural := 0;

        procedure fail(msg : string) is
        begin
            report g_name & ": " & msg severity error;
            v_errors := v_errors + 1;
        end procedure;

        function total(counts : t_cycle_counts; first, last : natural) return natural is
            variable v_sum : natural := 0;
        begin
            for i in first to last loop
                v_sum := v_sum + counts(i);
            end loop;
            return v_sum;
        end function;
    begin
        if rising_edge(clock) then
            if dma_resp.dack = '1' and line >= c_settle_lines then
                v_reads := v_reads + 1;
                if dma_resp.data /= c_io_value then
                    v_missed_io := v_missed_io + 1;
                end if;
            end if;

            -- the cycle that has just ended is counted when PHI2 falls
            if v_phi2_d = '1' and phi2 = '0' then
                if line >= c_settle_lines then
                    if v_undriven_now  then v_undriven(v_cycle) := v_undriven(v_cycle) + 1; end if;
                    if v_vic_hit_now   then v_vic_hits(v_cycle) := v_vic_hits(v_cycle) + 1; end if;
                    if v_write_now     then v_writes(v_cycle)   := v_writes(v_cycle) + 1;   end if;
                    if v_as_read_now   then v_as_read           := v_as_read + 1;           end if;
                    if v_rw_glitch_now then v_rw_glitches       := v_rw_glitches + 1;       end if;
                end if;
                v_undriven_now  := false;
                v_vic_hit_now   := false;
                v_write_now     := false;
                v_as_read_now   := false;
                v_rw_glitch_now := false;
                v_rw_seen       := false;
                v_since_fall    := 0;
            else
                v_since_fall    := v_since_fall + 1;
            end if;
            if v_phi2_d = '0' and phi2 = '1' then
                v_since_rise := 0;
            else
                v_since_rise := v_since_rise + 1;
            end if;
            v_phi2_d := phi2;
            v_cycle  := cycle;

            v_vic_cycle := (v_cycle >= c_first_vic) and (v_cycle <= c_last_vic);
            v_cpu_half  := (phi2 = '1') and not v_vic_cycle;
            v_drives    := (address_tri_l = '1') or (address_tri_h = '1') or (rwn_tri = '1');

            if dma_n = '0' then
                -- 100 ns into its half the cartridge has to be on the bus, with everything
                if v_cpu_half and v_since_rise >= 5 then
                    if address_tri_l /= '1' or address_tri_h /= '1' or rwn_tri /= '1' then
                        v_undriven_now := true;
                    end if;
                end if;
                -- 60 ns into a cycle of the VIC the cartridge has to be gone, until the cycle ends
                if v_vic_cycle and v_since_fall >= 3 then
                    if v_drives or data_tri = '1' then
                        v_vic_hit_now := true;
                    end if;
                end if;
                if v_cpu_half and rwn_tri = '1' then
                    if rwn_out = '0' or data_tri = '1' then
                        v_write_now := true;
                    end if;
                    if rwn_out = '1' and unsigned(address_out) = c_write_addr then
                        v_as_read_now := true;
                    end if;
                    if v_rw_seen and rwn_out /= v_rw_value then
                        v_rw_glitch_now := true;
                    end if;
                    v_rw_seen  := true;
                    v_rw_value := rwn_out;
                end if;
            end if;

            if finished then
                report g_name & ": undriven CPU halves " & integer'image(total(v_undriven, 0, c_cycles_per_line-1))
                     & " (third cycle after BA low: " & integer'image(v_undriven(c_first_ba_low + 2)) & ")"
                     & ", cycles of the VIC driven " & integer'image(total(v_vic_hits, 0, c_cycles_per_line-1))
                     & ", writes in the three cycles after BA low " & integer'image(v_writes(c_first_ba_low))
                     & "/" & integer'image(v_writes(c_first_ba_low + 1))
                     & "/" & integer'image(v_writes(c_first_ba_low + 2))
                     & ", waiting writes shown as reads " & integer'image(v_as_read)
                     & ", R/W changes within a half " & integer'image(v_rw_glitches)
                     & ", reads that missed the I/O chip " & integer'image(v_missed_io)
                     & " of " & integer'image(v_reads);

                if total(v_undriven, 0, c_cycles_per_line-1) /= 0 then
                    fail("a PHI2 half of the CPU is not driven");
                end if;
                if total(v_vic_hits, 0, c_cycles_per_line-1) /= 0 then
                    fail("the cartridge drives the bus in a cycle of the VIC");
                end if;
                if v_writes(c_first_ba_low) = 0 then
                    fail("no DMA write in the first cycle after BA low");
                end if;
                if total(v_writes, c_first_ba_low + 1, c_last_vic) /= 0 then
                    fail("a DMA write later than the first cycle after BA low");
                end if;
                if v_rw_glitches /= 0 then
                    fail("R/W changes within a half cycle");
                end if;
                if v_missed_io /= 0 or v_reads = 0 then
                    fail("a DMA read missed the I/O chip");
                end if;
                errors <= v_errors;
                done   <= true;
            end if;
        end if;
    end process;
end architecture;

library ieee;
use ieee.std_logic_1164.all;

entity tb_slot_ba_low_cycles is
end entity;

architecture test of tb_slot_ba_low_cycles is
    signal done     : boolean_vector(0 to 2) := (others => false);
    type t_naturals is array(natural range <>) of natural;
    signal errors   : t_naturals(0 to 2) := (others => 0);
begin
    -- PHI2 as it is, 1020 ns to a cycle
    i_plain: entity work.slot_ba_low_cycles_run
    generic map (
        g_name          => "edge recovery off",
        g_edge_recover  => '0',
        g_phi2_high     => 500 ns,
        g_phi2_low      => 520 ns )
    port map (
        done            => done(0),
        errors          => errors(0) );

    -- the recovered edge comes about when the real one does
    i_recover: entity work.slot_ba_low_cycles_run
    generic map (
        g_name          => "edge recovery on",
        g_edge_recover  => '1',
        g_phi2_high     => 500 ns,
        g_phi2_low      => 520 ns )
    port map (
        done            => done(1),
        errors          => errors(1) );

    -- the recovered edge comes 60 ns before the real one
    i_recover_early: entity work.slot_ba_low_cycles_run
    generic map (
        g_name          => "edge recovery on, PHI2 low for 560 ns",
        g_edge_recover  => '1',
        g_phi2_high     => 440 ns,
        g_phi2_low      => 560 ns )
    port map (
        done            => done(2),
        errors          => errors(2) );

    process
    begin
        wait until done(0) and done(1) and done(2);
        assert errors(0) + errors(1) + errors(2) = 0
            report "tb_slot_ba_low_cycles: FAILED" severity failure;
        report "tb_slot_ba_low_cycles: passed";
        wait;
    end process;
end architecture;
