--------------------------------------------------------------------------------
-- Gideon's Logic B.V. - Copyright 2026
--
-- Description: Noise source for the 'trng' block: a number of free running ring
--              oscillators of different lengths (3, 5, 7.. inverters), each
--              sampled by the system clock. The randomness is in the jitter of
--              the rings with respect to that clock.
--
--              Each inverter is followed by a transparent latch, like in the
--              neoTRNG by Stephan Nolting. The latches open one by one after
--              reset, controlled by a shift register. Therefore, the synthesis
--              tool cannot reduce the ring to a single inverter, there is no
--              purely combinatorial loop, and no vendor specific primitives are
--              needed. It also starts each ring with one edge.
--
--              The 'after' clause is only there to let the rings oscillate in
--              simulation. There they have no jitter, so the simulated output
--              is the same in every run.
--------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;

entity trng_rings is
generic (
    g_rings     : positive := 6
);
port (
    clock       : in  std_logic;
    reset       : in  std_logic;
    raw_o       : out std_logic_vector(g_rings-1 downto 0) -- one sample of each ring, every clock
);
end entity;

architecture arch of trng_rings is
    constant c_max_stages : positive := 2*g_rings + 1;
    signal run          : std_logic := '0';
    signal gate         : std_logic_vector(c_max_stages-1 downto 0) := (others => '0');
    -- Quartus would use global clock lines for the latch enables. Other tools ignore this.
    attribute altera_attribute : string;
    attribute altera_attribute of gate : signal is "-name GLOBAL_SIGNAL OFF";
    signal ring_out     : std_logic_vector(g_rings-1 downto 0);
    signal sample_meta  : std_logic_vector(g_rings-1 downto 0) := (others => '0');
    signal sample       : std_logic_vector(g_rings-1 downto 0) := (others => '0');
begin
    process(clock)
    begin
        if rising_edge(clock) then
            run  <= '1';
            gate <= gate(gate'high-1 downto 0) & run;
            if reset = '1' then
                run  <= '0';
                gate <= (others => '0');
            end if;
            -- Two stages, because the rings are asynchronous to the clock
            sample_meta <= ring_out;
            sample      <= sample_meta;
        end if;
    end process;
    raw_o <= sample;

    r_ring: for r in 0 to g_rings-1 generate
        constant c_stages : positive := 2*r + 3;
        signal q          : std_logic_vector(c_stages-1 downto 0);
    begin
        r_stage: for s in 0 to c_stages-1 generate
            signal prev   : std_logic;
        begin
            prev <= q((s + c_stages - 1) mod c_stages);

            process(run, gate, prev)
            begin
                if run = '0' then
                    q(s) <= '0';
                elsif gate(s) = '1' then
                    q(s) <= not prev after 1 ns;
                end if;
            end process;
        end generate;
        ring_out(r) <= q(c_stages-1);
    end generate;
end architecture;
