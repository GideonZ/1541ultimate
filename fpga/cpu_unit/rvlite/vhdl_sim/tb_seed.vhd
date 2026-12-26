--------------------------------------------------------------------------------
-- Gideon's Logic B.V. - Copyright 2026
--
-- Description: Test of the 'seed' CSR in the CPU. It runs ../test/seedtest.s on
--              the core. The data bus is randomly not ready in cycles without a
--              memory request, like the data cache does. A random word should
--              then still be given only once.
--------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use ieee.math_real.all;

library work;
use work.core_pkg.all;
use work.tl_string_util_pkg.all;

entity tb_seed is
generic (
    g_forwarding : boolean := false;
    g_stalls     : boolean := true );
end entity;

architecture test of tb_seed is
    type t_words is array(natural range <>) of std_logic_vector(31 downto 0);
    constant c_program : t_words := ( -- output of ../test/seedtest.s
        X"00000297", X"05828293", X"30529073", X"00001437",
        X"01000493", X"00200913", X"01501573", X"01E55593",
        X"FF259CE3", X"00A42023", X"FFF48493", X"FE0496E3",
        X"01502573", X"01503573", X"01506573", X"01507573",
        X"01505573", X"0150E573", X"01592573", X"34002573",
        X"00042423", X"0000006F", X"34202373", X"00642223",
        X"34102373", X"00430313", X"34131073", X"30200073" );

    signal clock        : std_logic := '0';
    signal reset        : std_logic := '1';
    signal imem_req     : t_imem_req;
    signal imem_resp    : t_imem_resp := (dat_i => X"00000000", ena_i => '1');
    signal dmem_req     : t_dmem_req;
    signal dmem_resp    : t_dmem_resp;
    signal stall        : std_logic := '0';
    signal test_done    : boolean := false;
    signal done         : boolean := false;
begin
    clock <= not clock after 2 ns when not done else '0';

    i_core: entity work.core
    generic map (
        g_forwarding => g_forwarding,
        g_trng       => true
    )
    port map (
        clock        => clock,
        reset        => reset,
        irq          => '0',
        imem_req     => imem_req,
        imem_resp    => imem_resp,
        dmem_req     => dmem_req,
        dmem_resp    => dmem_resp
    );

    p_imem: process(clock)
        variable index : natural;
    begin
        if rising_edge(clock) then
            if imem_req.ena_o = '1' then
                index := to_integer(unsigned(imem_req.adr_o(11 downto 2)));
                if index < c_program'length then
                    imem_resp.dat_i <= c_program(index);
                else
                    imem_resp.dat_i <= X"00000013";
                end if;
            end if;
        end if;
    end process;

    dmem_resp.dat_i <= X"00000000";
    dmem_resp.ena_i <= dmem_req.ena_o or not stall;

    p_dmem: process(clock)
        variable seed1  : positive := 1;
        variable seed2  : positive := 2;
        variable rnd    : real;
        variable words  : t_words(0 to 15);
        variable count  : natural := 0;
        variable traps  : natural := 0;
    begin
        if rising_edge(clock) then
            uniform(seed1, seed2, rnd);
            stall <= '0';
            if g_stalls and rnd < 0.5 then
                stall <= '1';
            end if;

            if reset = '0' and dmem_req.ena_o = '1' and dmem_resp.ena_i = '1' then
                assert dmem_req.we_o = '1'
                    report "Unexpected read from memory" severity failure;
                case dmem_req.adr_o is
                when X"00001000" =>
                    report "Random word " & hstr(dmem_req.dat_o);
                    assert traps = 0 and count < 16
                        report "Unexpected random word" severity failure;
                    assert dmem_req.dat_o(31 downto 16) = X"8000"
                        report "Status is not ES16" severity failure;
                    -- The rings have no jitter in simulation, so this does not depend on luck
                    for i in 0 to count-1 loop
                        assert words(i) /= dmem_req.dat_o
                            report "Random word was given twice" severity failure;
                    end loop;
                    words(count) := dmem_req.dat_o;
                    count := count + 1;
                when X"00001004" =>
                    assert count = 16 and dmem_req.dat_o = X"00000002"
                        report "Unexpected trap, cause " & hstr(dmem_req.dat_o) severity failure;
                    traps := traps + 1;
                when X"00001008" =>
                    assert count = 16
                        report "Not all random words seen" severity failure;
                    assert traps = 4
                        report "Expected 4 illegal instruction traps, got " & integer'image(traps) severity failure;
                    report "tb_seed: test passed";
                    test_done <= true;
                when others =>
                    report "Unexpected write to " & hstr(dmem_req.adr_o) severity failure;
                end case;
            end if;
        end if;
    end process;

    process
    begin
        reset <= '1', '0' after 100 ns;
        wait until test_done for 1 ms;
        assert test_done report "tb_seed: time-out" severity failure;
        reset <= '1'; -- stops the rings
        wait for 100 ns;
        done <= true;
        wait;
    end process;
end architecture;
