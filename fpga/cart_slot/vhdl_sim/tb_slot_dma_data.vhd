--------------------------------------------------------------------------------
-- When does the cartridge put its DMA write data on the bus, and when does it
-- take it off?
--
-- PHI2 goes through two registers, as in slot_server_v4, before slot_timing sees
-- it, and it is not synchronous to the clock. Each run checks the number of
-- clocks, and reports the times from the PHI2 pin in ns. Delays of pads and
-- buffers are not included.
--
--   * start, edge recovery off: clocks after PHI2 has risen behind the registers
--   * start, edge recovery on:  clocks after PHI2 has fallen behind the registers
--   * end:                      clocks after PHI2 has fallen behind the registers
--
-- If the start is moved on purpose, change g_start in the runs below too.
--------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity slot_dma_data_run is
generic (
    g_name          : string;
    g_frequency     : natural;
    g_edge_recover  : std_logic;
    g_phi2_half     : time;
    g_start         : natural;
    g_end           : natural := 2 );
port (
    done            : out boolean := false;
    errors          : out natural := 0 );
end entity;

architecture test of slot_dma_data_run is
    constant c_clock_half   : time := 500 ms / g_frequency;
    constant c_settle       : natural := 10;
    constant c_cycles       : natural := 1000;

    signal clock            : std_logic := '0';
    signal reset            : std_logic := '1';
    signal finished         : boolean := false;
    signal phi2             : std_logic := '0';
    signal phi2_f           : std_logic := '0';
    signal phi2_c           : std_logic := '0';
    signal dma_data_out     : std_logic;
begin
    clock <= not clock after c_clock_half when not finished;
    reset <= '1', '0' after 100 ns;
    phi2  <= not phi2 after g_phi2_half when not finished;

    phi2_f <= phi2 when falling_edge(clock);
    phi2_c <= phi2_f when rising_edge(clock);

    i_timing: entity work.slot_timing
    generic map (
        g_frequency     => g_frequency )
    port map (
        clock           => clock,
        reset           => reset,
        PHI2            => phi2_c,
        BA              => '1',
        serve_vic       => '0',
        serve_enable    => '0',
        serve_inhibit   => '0',
        edge_recover    => g_edge_recover,
        clear_inhibit   => '0',
        dma_data_out    => dma_data_out );

    process
        variable t_rise, t_fall       : time := 0 ns;   -- at the pin
        variable t_rise_c, t_fall_c   : time := 0 ns;   -- behind the registers
        variable start_min, end_min   : time := 1 ms;
        variable start_max, end_max   : time := 0 ns;
        variable clocks, starts, ends : natural := 0;
        variable err                  : natural := 0;
    begin
        while ends < c_settle + c_cycles and now < 2 ms loop
            wait on phi2, phi2_c, dma_data_out for 10 us;
            if phi2'event and phi2 = '1' then t_rise := now; end if;
            if phi2'event and phi2 = '0' then t_fall := now; end if;
            if phi2_c'event and phi2_c = '1' then t_rise_c := now; end if;
            if phi2_c'event and phi2_c = '0' then t_fall_c := now; end if;

            if dma_data_out'event and dma_data_out = '1' then
                starts := starts + 1;
                if starts > c_settle then
                    if g_edge_recover = '1' then
                        clocks := (now - t_fall_c + c_clock_half) / (2 * c_clock_half);
                    else
                        clocks := (now - t_rise_c + c_clock_half) / (2 * c_clock_half);
                    end if;
                    if clocks /= g_start then
                        err := err + 1;
                    end if;
                    start_min := minimum(start_min, now - t_rise);
                    start_max := maximum(start_max, now - t_rise);
                end if;
            elsif dma_data_out'event and dma_data_out = '0' and starts > 0 then
                ends := ends + 1;
                if ends > c_settle then
                    clocks := (now - t_fall_c + c_clock_half) / (2 * c_clock_half);
                    if clocks /= g_end then
                        err := err + 1;
                    end if;
                    end_min := minimum(end_min, now - t_fall);
                    end_max := maximum(end_max, now - t_fall);
                end if;
            end if;
        end loop;

        -- data that never comes, or not in every cycle, is an error too
        if ends < c_settle + c_cycles or starts < ends then
            err := err + 1;
        end if;
        report g_name & ": start " & integer'image(start_min / 1 ns) & " to " & integer'image(start_max / 1 ns)
             & " ns after PHI2 rises, end " & integer'image(end_min / 1 ns) & " to " & integer'image(end_max / 1 ns)
             & " ns after it falls, " & integer'image(starts) & " starts, " & integer'image(err) & " errors";
        errors   <= err;
        finished <= true;
        done     <= true;
        wait;
    end process;
end architecture;

library ieee;
use ieee.std_logic_1164.all;

entity tb_slot_dma_data is
end entity;

architecture tb of tb_slot_dma_data is
    constant c_pal          : time := 507.48 ns;    -- half a cycle at 985248 Hz
    constant c_ntsc         : time := 488.89 ns;    -- half a cycle at 1022727 Hz
    type t_naturals is array(natural range <>) of natural;
    type t_booleans is array(natural range <>) of boolean;
    signal errors           : t_naturals(0 to 7);
    signal done             : t_booleans(0 to 7);
begin
    i0: entity work.slot_dma_data_run generic map ("62.5 MHz, PAL, recovery on",   62_500_000, '1', c_pal,  41) port map (done(0), errors(0));
    i1: entity work.slot_dma_data_run generic map ("62.5 MHz, PAL, recovery off",  62_500_000, '0', c_pal,  10) port map (done(1), errors(1));
    i2: entity work.slot_dma_data_run generic map ("50 MHz, PAL, recovery on",     50_000_000, '1', c_pal,  33) port map (done(2), errors(2));
    i3: entity work.slot_dma_data_run generic map ("50 MHz, PAL, recovery off",    50_000_000, '0', c_pal,   8) port map (done(3), errors(3));
    i4: entity work.slot_dma_data_run generic map ("62.5 MHz, NTSC, recovery on",  62_500_000, '1', c_ntsc, 41) port map (done(4), errors(4));
    i5: entity work.slot_dma_data_run generic map ("62.5 MHz, NTSC, recovery off", 62_500_000, '0', c_ntsc, 10) port map (done(5), errors(5));
    i6: entity work.slot_dma_data_run generic map ("50 MHz, NTSC, recovery on",    50_000_000, '1', c_ntsc, 33) port map (done(6), errors(6));
    i7: entity work.slot_dma_data_run generic map ("50 MHz, NTSC, recovery off",   50_000_000, '0', c_ntsc,  8) port map (done(7), errors(7));

    process
        variable total : natural := 0;
    begin
        wait until done = (0 to 7 => true);
        for i in errors'range loop
            total := total + errors(i);
        end loop;
        assert total = 0 report "DMA write data at the wrong moment: " & integer'image(total) & " errors" severity failure;
        report "PASSED: the DMA write data starts and ends at the right clock in all runs";
        wait;
    end process;
end architecture;
