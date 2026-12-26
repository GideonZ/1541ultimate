--------------------------------------------------------------------------------
-- Gideon's Logic B.V. - Copyright 2026
--
-- Description: Test of the true random number generator. The ring oscillators
--              run in simulation, but have no jitter. So this tests the logic
--              and the health tests, and says nothing about the randomness.
--------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

library work;
use work.tl_string_util_pkg.all;

entity tb_trng is

end entity;

architecture test of tb_trng is
    constant c_rings    : natural := 6;
    constant c_window_bits : natural := 10; -- shorter than default, to limit the simulation time
    constant c_window   : natural := 2**c_window_bits;
    constant c_bist     : std_logic_vector(1 downto 0) := "00";
    constant c_wait     : std_logic_vector(1 downto 0) := "01";
    constant c_es16     : std_logic_vector(1 downto 0) := "10";
    constant c_dead     : std_logic_vector(1 downto 0) := "11";

    type t_fault is (none, all_stopped, most_stopped, one_stopped, mostly_zero, long_run);
    signal fault        : t_fault := none;
    signal clock        : std_logic := '0';
    signal reset        : std_logic := '1';
    signal rings        : std_logic_vector(c_rings-1 downto 0);
    signal raw          : std_logic_vector(c_rings-1 downto 0);
    signal read         : std_logic := '0';
    signal seed         : std_logic_vector(31 downto 0);
    signal raw_write    : std_logic := '0';
    signal raw_select   : std_logic_vector(2 downto 0) := "000";
    signal raw_read     : std_logic := '0';
    signal raw_word     : std_logic_vector(31 downto 0);
    signal history      : std_logic_vector(0 to 255) := (others => '0'); -- selected source, last one in 0
    signal phase        : natural := 0;
    signal done         : boolean := false;
    alias  opst         : std_logic_vector(1 downto 0) is seed(31 downto 30);
begin
    clock <= not clock after 5 ns when not done else '0';

    i_rings: entity work.trng_rings
    generic map (
        g_rings => c_rings
    )
    port map (
        clock   => clock,
        reset   => reset,
        raw_o   => rings
    );

    i_trng: entity work.trng
    generic map (
        g_rings       => c_rings,
        g_window_bits => c_window_bits,
        g_raw_access  => true
    )
    port map (
        clock   => clock,
        reset   => reset,
        raw_i   => raw,
        read_i  => read,
        seed_o  => seed,

        raw_write_i  => raw_write,
        raw_select_i => raw_select,
        raw_read_i   => raw_read,
        raw_o        => raw_word
    );

    process(clock)
        variable v  : std_logic;
    begin
        if rising_edge(clock) then
            if raw_select = "000" then
                v := raw(0) xor raw(1) xor raw(2) xor raw(3) xor raw(4) xor raw(5);
            else
                v := raw(to_integer(unsigned(raw_select)) - 1);
            end if;
            history <= v & history(0 to 254);
        end if;
    end process;

    phase <= (phase + 1) mod c_window when rising_edge(clock);

    process(fault, rings, phase)
    begin
        raw <= rings;
        case fault is
        when none =>
            null;
        when all_stopped =>
            raw <= (others => '1');
        when most_stopped =>
            raw(c_rings-1 downto 2) <= (others => '0');
        when one_stopped =>
            raw(3) <= '1';
        when mostly_zero => -- 1 in 32 bits is set, while most rings do toggle
            raw <= (others => '0');
            if phase mod 32 = 0 then
                raw(2 downto 0) <= "111";
            elsif phase mod 32 = 1 then
                raw(5 downto 4) <= "11";
            end if;
        when long_run => -- 300 equal bits, once per window
            if phase < 300 then
                raw <= (others => '0');
            end if;
        end case;
    end process;

    process
        variable previous   : std_logic_vector(31 downto 0) := (others => '0');

        procedure clocks(n : natural) is
        begin
            for i in 1 to n loop
                wait until rising_edge(clock);
            end loop;
            wait for 1 ps;
        end procedure;

        procedure do_read is
        begin
            read <= '1';
            clocks(1);
            read <= '0';
            wait for 1 ps;
        end procedure;

        procedure check(expected : std_logic_vector(1 downto 0); msg : string) is
        begin
            assert opst = expected
                report msg & ": seed = " & hstr(seed) severity failure;
            assert expected = c_es16 or seed(29 downto 0) = (29 downto 0 => '0')
                report msg & ": entropy bits not zero" severity failure;
        end procedure;

        -- The word became valid at the last clock, and the samples have one register in the
        -- trng block, so sample 29 is in history(1) and sample 0 in history(30). 'age' is the
        -- number of clocks that the word is waiting already.
        procedure check_raw(age : natural; lost : std_logic; msg : string) is
        begin
            assert raw_word(31) = '1' and raw_word(30) = lost
                report msg & ": bad flags " & hstr(raw_word) severity failure;
            for i in 0 to 29 loop
                assert raw_word(i) = history(30 - i + age)
                    report msg & ": bad sample " & integer'image(i) severity failure;
            end loop;
        end procedure;

        procedure do_raw_read is
        begin
            raw_read <= '1';
            clocks(1);
            raw_read <= '0';
            wait for 1 ps;
        end procedure;

        procedure do_reset is
        begin
            reset <= '1';
            clocks(5);
            reset <= '0';
            clocks(1);
        end procedure;

        -- After a failure: BIST until a good window was seen and the alarm was read
        procedure check_failure(f : t_fault) is
        begin
            clocks(c_window);
            check(c_es16, "Before " & t_fault'image(f));
            fault <= f;
            clocks(2*c_window);
            check(c_bist, "During " & t_fault'image(f));
            fault <= none;
            clocks(3*c_window);
            check(c_bist, "Alarm should be latched after " & t_fault'image(f));
            do_read;
            check(c_es16, "Recovered from " & t_fault'image(f));
        end procedure;
    begin
        -- Startup, polled continuously
        do_reset;
        check(c_bist, "After reset");
        clocks(c_window - 10);
        check(c_bist, "First window");
        clocks(20);
        check(c_wait, "Second window");
        clocks(c_window);

        -- Each word can be read once
        for i in 1 to 20 loop
            check(c_es16, "Word available");
            assert seed(29 downto 16) = (29 downto 16 => '0') and seed /= previous
                report "Bad word " & hstr(seed) severity failure;
            previous := seed;
            do_read;
            check(c_wait, "Word should be cleared by reading it");
            do_read;
            check(c_wait, "Reading in WAIT state");
            clocks(c_window - 2);
        end loop;

        -- A word that is not read, is replaced
        previous := seed;
        clocks(c_window);
        check(c_es16, "Word not read");
        assert seed /= previous
            report "Word should be refreshed" severity failure;

        -- Raw samples: first the mixed bit, then each ring
        for i in 0 to c_rings loop
            raw_select <= std_logic_vector(to_unsigned(i, 3));
            raw_write  <= '1';
            clocks(1);
            raw_write  <= '0';
            clocks(29);
            assert raw_word(31 downto 30) = "00" report "Raw samples too early" severity failure;
            clocks(1);
            for j in 1 to 10 loop
                check_raw(0, '0', "Raw samples");
                clocks(j);
                check_raw(j, '0', "Raw samples, read later");
                do_raw_read;
                assert raw_word(31 downto 30) = "00" report "Raw samples not cleared" severity failure;
                clocks(29 - j);
            end loop;
            -- Reading in the same clock in which new samples arrive loses nothing
            clocks(29);
            do_raw_read;
            check_raw(0, '0', "Raw samples, read at the last moment");
            clocks(30);
            check_raw(0, '1', "Raw samples lost");
            do_raw_read;
            clocks(29);
            check_raw(0, '0', "Raw samples after loss");
        end loop;
        clocks(2*c_window);

        -- Health tests
        check_failure(all_stopped);
        check_failure(most_stopped);
        check_failure(mostly_zero);
        check_failure(long_run);

        fault <= one_stopped;
        clocks(5*c_window);
        check(c_es16, "One silent ring is allowed");

        -- Permanent failure
        fault <= all_stopped;
        clocks(7*c_window);
        check(c_bist, "Not dead yet");
        clocks(2*c_window);
        check(c_dead, "Permanent failure");
        fault <= none;
        clocks(3*c_window);
        do_read;
        check(c_dead, "Dead until reset");
        do_reset;
        check(c_bist, "Reset after dead");
        clocks(2*c_window + 10);
        check(c_es16, "Alive after reset");

        report "tb_trng: test passed";
        reset <= '1'; -- stops the rings
        clocks(5);
        done <= true;
        wait;
    end process;
end architecture;
