--------------------------------------------------------------------------------
-- Gideon's Logic B.V. - Copyright 2026
--
-- Description: True random number generator, that implements the 'seed' CSR of
--              the RiscV Zkr extension. The raw samples of the ring oscillators
--              (see trng_rings) are XORed, and 2**g_window_bits of these bits
--              are compressed into one 16 bit word by a CRC. The CRC starts at
--              zero for each word, such that a dead noise source is not hidden
--              behind the state of a pseudo random generator.
--
--              seed(31..30): "00" = BIST: startup, or a health test failed
--                            "01" = WAIT: no random word available yet
--                            "10" = ES16: seed(15..0) is a random word
--                            "11" = DEAD: health tests keep failing
--
--              A random word can be read only once; 'read_i' clears it. When it
--              is not read, it is replaced by a new word after each window.
--
--              Health tests are done on the raw bits in every window. They are
--              meant to detect the failure of the noise source, and do not
--              measure its entropy:
--              * Repetition count: 256 equal bits in a row
--              * Proportion: less than 1/16th zeros or ones in the window
--              * Activity: more than half of the rings did not toggle at all.
--                (A single ring is allowed to be silent, because it could run
--                at almost exactly a multiple of the clock frequency.)
--
--              A failure clears the current word. The next window that passes
--              is only used as a test, just like after reset.
--
--              With g_raw_access, software can also read the raw bits, in order
--              to measure the quality of the noise source. Use this only for
--              tests. Writing raw_select_i starts the capture of the mixed bit
--              (0) or of a single ring (1 = shortest). raw_o then gives:
--              bit 31:     30 new samples available; cleared by raw_read_i
--              bit 30:     samples were lost just before these ones
--              bits 29..0: samples of 30 consecutive clocks, the first in bit 0
--------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity trng is
generic (
    g_rings         : positive := 6;
    g_window_bits   : positive := 12; -- 2**n raw bits for 16 random bits. At least 9.
    g_raw_access    : boolean := false -- needs g_rings <= 7
);
port (
    clock       : in  std_logic;
    reset       : in  std_logic;
    raw_i       : in  std_logic_vector(g_rings-1 downto 0);
    read_i      : in  std_logic;
    seed_o      : out std_logic_vector(31 downto 0);

    raw_write_i : in  std_logic := '0';
    raw_select_i: in  std_logic_vector(2 downto 0) := "000";
    raw_read_i  : in  std_logic := '0';
    raw_o       : out std_logic_vector(31 downto 0)
);
end entity;

architecture arch of trng is
    constant c_poly     : std_logic_vector(15 downto 0) := X"6801"; -- x^16+x^14+x^13+x^11+1 (primitive)
    constant c_max_fail : natural := 7; -- one more failure in a row is fatal

    signal raw_d        : std_logic_vector(g_rings-1 downto 0) := (others => '0');
    signal mixed        : std_logic := '0';
    signal mixed_d      : std_logic := '0';

    signal count        : unsigned(g_window_bits-1 downto 0) := (others => '0');
    signal crc          : std_logic_vector(15 downto 0) := (others => '0');
    signal ones         : unsigned(g_window_bits-1 downto 0) := (others => '0');
    signal same         : unsigned(7 downto 0) := (others => '0');
    signal stuck        : std_logic := '0';
    signal active       : std_logic_vector(g_rings-1 downto 0) := (others => '0');
    signal healthy      : std_logic;

    signal testing      : std_logic := '1'; -- last window was not good, or there was none
    signal alarm        : std_logic := '0'; -- failure that software did not see yet
    signal dead         : std_logic := '0';
    signal fails        : natural range 0 to c_max_fail := 0;
    signal word         : std_logic_vector(15 downto 0) := (others => '0');
    signal word_valid   : std_logic := '0';

    function xor_all(a : std_logic_vector) return std_logic is
        variable v : std_logic := '0';
    begin
        for i in a'range loop
            v := v xor a(i);
        end loop;
        return v;
    end function;

    function count_ones(a : std_logic_vector) return natural is
        variable v : natural range 0 to a'length := 0;
    begin
        for i in a'range loop
            if a(i) = '1' then
                v := v + 1;
            end if;
        end loop;
        return v;
    end function;
begin
    -- When all bits in the window are one, the counter wraps to zero, which is also a failure.
    healthy <= '1' when stuck = '0' and
                        ones(ones'high downto ones'high-3) /= "0000" and
                        ones(ones'high downto ones'high-3) /= "1111" and
                        2 * count_ones(active) >= g_rings else '0';

    process(clock)
        variable crc_next   : std_logic_vector(15 downto 0);
    begin
        if rising_edge(clock) then
            raw_d   <= raw_i;
            mixed   <= xor_all(raw_i);
            mixed_d <= mixed;

            -- Compress
            crc_next := crc(14 downto 0) & '0';
            if (crc(15) xor mixed) = '1' then
                crc_next := crc_next xor c_poly;
            end if;
            crc   <= crc_next;
            count <= count + 1;

            -- Collect health information
            active <= active or (raw_i xor raw_d);
            if mixed = '1' then
                ones <= ones + 1;
            end if;
            if mixed /= mixed_d then
                same <= (others => '0');
            elsif same = 254 then -- this is the 256th equal bit
                stuck <= '1';
            else
                same <= same + 1;
            end if;

            -- Read by software: a word is given only once
            if read_i = '1' then
                alarm <= '0';
                if alarm = '0' and testing = '0' then
                    word <= (others => '0');
                    word_valid <= '0';
                end if;
            end if;

            -- End of window; the last raw bit is not used
            if signed(count) = -1 then
                crc    <= (others => '0');
                ones   <= (others => '0');
                active <= (others => '0');
                stuck  <= '0';

                if healthy = '1' then
                    fails   <= 0;
                    testing <= '0';
                    if testing = '0' then
                        word <= crc;
                        word_valid <= '1';
                    end if;
                else
                    testing <= '1';
                    alarm   <= '1';
                    word    <= (others => '0');
                    word_valid <= '0';
                    if fails = c_max_fail then
                        dead <= '1';
                    else
                        fails <= fails + 1;
                    end if;
                end if;
            end if;

            if reset = '1' then
                count      <= (others => '0');
                crc        <= (others => '0');
                ones       <= (others => '0');
                same       <= (others => '0');
                active     <= (others => '0');
                stuck      <= '0';
                testing    <= '1';
                alarm      <= '0';
                dead       <= '0';
                fails      <= 0;
                word       <= (others => '0');
                word_valid <= '0';
            end if;
        end if;
    end process;

    process(dead, testing, alarm, word_valid, word)
    begin
        seed_o <= (others => '0');
        if dead = '1' then
            seed_o(31 downto 30) <= "11";
        elsif testing = '1' or alarm = '1' then
            seed_o(31 downto 30) <= "00";
        elsif word_valid = '0' then
            seed_o(31 downto 30) <= "01";
        else
            seed_o(31 downto 30) <= "10";
            seed_o(15 downto 0)  <= word;
        end if;
    end process;

    r_raw: if g_raw_access generate
        signal source   : unsigned(2 downto 0) := (others => '0');
        signal shift    : std_logic_vector(29 downto 0) := (others => '0');
        signal hold     : std_logic_vector(29 downto 0) := (others => '0');
        signal bit_cnt  : natural range 0 to 29 := 0;
        signal valid    : std_logic := '0';
        signal overrun  : std_logic := '0';
    begin
        process(clock)
            variable sample     : std_logic;
            variable shift_next : std_logic_vector(29 downto 0);
        begin
            if rising_edge(clock) then
                sample := mixed;
                for i in 0 to g_rings-1 loop
                    if source = i+1 then
                        sample := raw_d(i);
                    end if;
                end loop;
                shift_next := sample & shift(29 downto 1);
                shift <= shift_next;

                if raw_read_i = '1' then
                    valid   <= '0';
                    overrun <= '0';
                end if;

                if bit_cnt = 29 then
                    bit_cnt <= 0;
                    hold    <= shift_next;
                    valid   <= '1';
                    overrun <= valid and not raw_read_i;
                else
                    bit_cnt <= bit_cnt + 1;
                end if;

                if raw_write_i = '1' then
                    source  <= unsigned(raw_select_i);
                    bit_cnt <= 0;
                    valid   <= '0';
                    overrun <= '0';
                end if;
            end if;
        end process;
        raw_o <= valid & overrun & hold;
    end generate;

    r_no_raw: if not g_raw_access generate
        raw_o <= (others => '0');
    end generate;
end architecture;
