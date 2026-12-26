--------------------------------------------------------------------------------
-- Gideon's Logic B.V. - Copyright 2026
--
-- Description: Checks that each access of the CPU is done exactly once, when the
--              field engine is busy during an access to the data port, and the
--              other way around. It runs ../test/overlap.s, that in each loop
--              reads and writes an I/O register once, and adds 1 to a register
--              of the field engine.
--------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use ieee.math_real.all;

library work;
use work.mem_bus_pkg.all;
use work.io_bus_pkg.all;

entity tb_fe_overlap is
generic (
    g_dcache     : boolean := true;
    g_forwarding : boolean := false );
end entity;

architecture test of tb_fe_overlap is
    type t_words is array(natural range <>) of std_logic_vector(31 downto 0);
    constant c_program : t_words := ( -- output of ../test/overlap.s
        X"10000437", X"200004B7", X"20004937", X"200029B7",
        X"00200293", X"00592423", X"FFF00293", X"0059A023",
        X"0012D293", X"0059A223", X"0004A023", X"0004A223",
        X"00100293", X"0454A023", X"0404A223", X"01000A37",
        X"001A0A13", X"00092503", X"00044583", X"60B02023",
        X"00092503", X"00B40223", X"00844603", X"01492023",
        X"0004A683", X"60D02223", X"FDDFF06F" );

    constant c_tag_cpu  : std_logic_vector(7 downto 0) := X"21";

    signal clock        : std_logic := '0';
    signal reset        : std_logic := '1';
    signal io_req       : t_io_req;
    signal io_resp      : t_io_resp := c_io_resp_init;
    signal mem_req      : t_mem_req_32;
    signal mem_resp     : t_mem_resp_32 := c_mem_resp_32_init;
    signal reads        : natural := 0; -- of I/O address 0
    signal writes       : natural := 0; -- of I/O address 4
    signal loops        : natural := 0;
    signal errors       : natural := 0;
    signal done         : boolean := false;
begin
    clock <= not clock after 5 ns when not done else '0';
    reset <= '1', '0' after 100 ns;

    i_cpu: entity work.rvlite_wrapper
    generic map (
        g_start_addr   => X"00000000",
        g_bootrom      => false,
        g_line_icache  => true,
        g_dcache       => g_dcache,
        g_forwarding   => g_forwarding,
        g_field_engine => true,
        g_tag_d        => c_tag_cpu
    )
    port map (
        clock          => clock,
        reset          => reset,
        io_req         => io_req,
        io_resp        => io_resp,
        io_busy        => open,
        mem_req        => mem_req,
        mem_resp       => mem_resp,
        snoop_req      => mem_req,
        snoop_resp     => mem_resp
    );

    -- I/O with a random delay; a read of address 0 returns how often it was read before
    p_io: process(clock)
        variable seed1, seed2 : positive := 7;
        variable rnd          : real;
        variable busy         : boolean := false;
    begin
        if rising_edge(clock) then
            uniform(seed1, seed2, rnd);
            io_resp <= c_io_resp_init;
            if busy and rnd < 0.3 then
                io_resp.ack <= '1';
                if io_req.address(3 downto 0) = X"0" then
                    io_resp.data <= std_logic_vector(to_unsigned((reads - 1) mod 256, 8));
                end if;
                busy := false;
            end if;
            if io_req.read = '1' or io_req.write = '1' then
                busy := true;
            end if;
            if io_req.read = '1' and io_req.address(3 downto 0) = X"0" then
                reads <= reads + 1;
            end if;
            if io_req.write = '1' and io_req.address(3 downto 0) = X"4" then
                writes <= writes + 1;
            end if;
        end if;
    end process;

    -- Memory; always ready, and reads zero outside of the program
    mem_resp.rack     <= mem_req.request;
    mem_resp.rack_tag <= mem_req.tag when mem_req.request = '1' else X"00";

    p_mem: process(clock)
        variable req1, req2 : t_mem_req_32 := c_mem_req_32_init;
        variable index      : natural;

        procedure check(name : string; actual, expected : natural) is
        begin
            if actual /= expected then
                errors <= errors + 1;
                assert errors >= 5
                    report name & ": expected " & integer'image(expected) & ", got " & integer'image(actual)
                    severity error;
            end if;
        end procedure;
    begin
        if rising_edge(clock) then
            mem_resp.dack_tag <= X"00";
            mem_resp.data     <= X"00000000";
            if req2.request = '1' and req2.read_writen = '1' then
                mem_resp.dack_tag <= req2.tag;
                index := to_integer(req2.address) / 4;
                if index < c_program'length then
                    mem_resp.data <= c_program(index);
                end if;
            end if;
            req2 := req1;
            req1 := mem_req;

            if reset = '0' and mem_req.request = '1' and mem_req.read_writen = '0' then
                if mem_req.address = X"600" then
                    check("I/O read", to_integer(unsigned(mem_req.data)), loops mod 256);
                elsif mem_req.address = X"604" then
                    check("I/O writes", writes, loops + 1);
                    check("Field engine", to_integer(unsigned(mem_req.data)), loops + 1);
                    loops <= loops + 1;
                end if;
            end if;
        end if;
    end process;

    process
    begin
        wait for 500 us;
        assert loops > 200
            report "Too little activity" severity failure;
        assert errors = 0
            report "tb_fe_overlap: " & integer'image(errors) & " errors in " & integer'image(loops) & " loops"
            severity failure;
        report "tb_fe_overlap: test passed, " & integer'image(loops) & " loops";
        done <= true;
        wait;
    end process;
end architecture;
