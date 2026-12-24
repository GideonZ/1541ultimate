--------------------------------------------------------------------------------
-- Gideon's Logic B.V. - Copyright 2026
--
-- Description: Self checking testbench for rvlite_wrapper with line_icache,
--              line_dcache and field_engine. It checks that every instruction
--              that uses the data port takes effect exactly once.
--              The CPU runs the program below from a memory model that accepts
--              requests at random moments and returns reads in order after a
--              random latency.
--              Part 1 of the program reads an I/O register while the field
--              engine is busy, and issues an engine command while the I/O read
--              is busy. The I/O register counts its reads and the command
--              increments an operand, so a repeated request is seen.
--              In part 2 a DMA master writes lines that the program keeps in
--              the data cache. Each write that hits makes the cache hold the
--              CPU for one cycle, also when no request is open. A store, a load
--              and a CSR write, each the first instruction after a jump and so
--              with an empty writeback stage before it, must not get lost.
--              The program counts the errors and stores the counts.
--------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use ieee.math_real.all;

library work;
use work.mem_bus_pkg.all;
use work.io_bus_pkg.all;

entity tb_rvlite_snoop is
generic (
    g_forwarding : boolean := false;    -- g_forwarding of the wrapper
    g_dma_rate   : real := 0.1;         -- chance per cycle that the DMA master issues a write
    g_max_cycles : natural := 200000 );
end entity;

architecture run of tb_rvlite_snoop is
    constant c_words    : natural := 1024;  -- 4 KB of memory
    constant c_dma_base : natural := 16#800#;
    constant c_results  : natural := 16#A00#;
    constant c_tag_dma  : std_logic_vector(7 downto 0) := X"30";
    constant c_tag_d    : std_logic_vector(7 downto 0) := X"21";

    type t_word_array is array(natural range <>) of std_logic_vector(31 downto 0);
    type t_nat_array  is array(natural range <>) of natural;

    constant c_program  : t_word_array(0 to c_words-1) := (
        -- set up
        16#000# => X"7FF00413", --          addi x8, x0, 2047
        16#001# => X"00140413", --          addi x8, x8, 1          ; x8: lines that the DMA master writes
        16#002# => X"10040493", --          addi x9, x8, 256        ; x9: line with two words of the program
        16#003# => X"20040F13", --          addi x30, x8, 512       ; x30: results
        16#004# => X"10000EB7", --          lui  x29, 0x10000       ; x29: I/O
        16#005# => X"20000E37", --          lui  x28, 0x20000       ; x28: field engine, operands
        16#006# => X"20004DB7", --          lui  x27, 0x20004       ; x27: field engine, commands
        16#007# => X"20002CB7", --          lui  x25, 0x20002       ; x25: field engine, modulus
        16#008# => X"00000A13", --          addi x20, x0, 0         ; x20: lost stores
        16#009# => X"00000A93", --          addi x21, x0, 0         ; x21: lost loads
        16#00A# => X"00000B13", --          addi x22, x0, 0         ; x22: lost CSR writes
        16#00B# => X"00000B93", --          addi x23, x0, 0         ; x23: repeated I/O reads
        16#00C# => X"00000793", --          addi x15, x0, 0         ; x15: expected value of the next I/O read
        16#00D# => X"00000513", --          addi x10, x0, 0         ; x10: value to store
        16#00E# => X"5A500613", --          addi x12, x0, 1445
        16#00F# => X"00C4A223", --          sw   x12, 4(x9)         ; constant for the load check
        -- part 1: field engine and I/O, each while the other one is busy
        16#010# => X"00800293", --          addi x5, x0, 8
        16#011# => X"005DA423", --          sw   x5, 8(x27)         ; eight words per operand; the RAM starts as zero
        16#012# => X"00100293", --          addi x5, x0, 1
        16#013# => X"005E2023", --          sw   x5, 0(x28)         ; register 0 = 1
        16#014# => X"040E2023", --          sw   x0, 64(x28)        ; register 1 = 0
        16#015# => X"FFF00313", --          addi x6, x0, -1
        16#016# => X"006CAE23", --          sw   x6, 28(x25)        ; top word of the modulus
        16#017# => X"000103B7", --          lui  x7, 0x00010
        16#018# => X"10138393", --          addi x7, x7, 257        ; command: register 1 = register 1 + register 0
        16#019# => X"02800D13", --          addi x26, x0, 40
        16#01A# => X"000E2683", -- part1:   lw   x13, 0(x28)        ; engine busy
        16#01B# => X"000EC703", --          lbu  x14, 0(x29)        ; must read once
        16#01C# => X"007DA023", --          sw   x7, 0(x27)         ; I/O busy: must be issued once
        16#01D# => X"40F702B3", --          sub  x5, x14, x15
        16#01E# => X"005B8BB3", --          add  x23, x23, x5
        16#01F# => X"00170793", --          addi x15, x14, 1
        16#020# => X"FFFD0D13", --          addi x26, x26, -1
        16#021# => X"FE0D12E3", --          bne  x26, x0, part1
        16#022# => X"040E2C03", --          lw   x24, 64(x28)       ; number of additions done
        16#023# => X"FD8C0C13", --          addi x24, x24, -40      ; x24: repeated engine commands
        16#024# => X"000F2C23", --          sw   x0, 24(x30)        ; starts the DMA master
        -- part 2: load, store and CSR write as the first instruction after a jump
        16#025# => X"12C00D13", --          addi x26, x0, 300
        16#026# => X"00150513", -- part2:   addi x10, x10, 1
        16#027# => X"00042283", --          lw   x5, 0(x8)          ; keep the line in the cache
        16#028# => X"02042283", --          lw   x5, 32(x8)
        16#029# => X"04042283", --          lw   x5, 64(x8)
        16#02A# => X"06042283", --          lw   x5, 96(x8)
        16#02B# => X"0040006F", --          j    store
        16#02C# => X"00A4A023", -- store:   sw   x10, 0(x9)         ; store under test
        16#02D# => X"0004A583", --          lw   x11, 0(x9)
        16#02E# => X"00A58463", --          beq  x11, x10, st_ok
        16#02F# => X"001A0A13", --          addi x20, x20, 1
        16#030# => X"08042283", -- st_ok:   lw   x5, 128(x8)
        16#031# => X"0A042283", --          lw   x5, 160(x8)
        16#032# => X"0C042283", --          lw   x5, 192(x8)
        16#033# => X"0E042283", --          lw   x5, 224(x8)
        16#034# => X"0040006F", --          j    load
        16#035# => X"0044A583", -- load:    lw   x11, 4(x9)         ; load under test
        16#036# => X"00C58463", --          beq  x11, x12, ld_ok
        16#037# => X"001A8A93", --          addi x21, x21, 1
        16#038# => X"0084A283", -- ld_ok:   lw   x5, 8(x9)
        16#039# => X"0040006F", --          j    csr
        16#03A# => X"34051073", -- csr:     csrw mscratch, x10      ; CSR write under test
        16#03B# => X"340025F3", --          csrr x11, mscratch
        16#03C# => X"00A58463", --          beq  x11, x10, csr_ok
        16#03D# => X"001B0B13", --          addi x22, x22, 1
        16#03E# => X"FFFD0D13", -- csr_ok:  addi x26, x26, -1
        16#03F# => X"F80D1EE3", --          bne  x26, x0, part2
        -- results, repeated: the first store ends the DMA writes
        16#040# => X"014F2023", -- result:  sw   x20, 0(x30)
        16#041# => X"015F2223", --          sw   x21, 4(x30)
        16#042# => X"016F2423", --          sw   x22, 8(x30)
        16#043# => X"017F2623", --          sw   x23, 12(x30)
        16#044# => X"018F2823", --          sw   x24, 16(x30)
        16#045# => X"000F2A23", --          sw   x0, 20(x30)        ; end of a round
        16#046# => X"FE9FF06F", --          j    result
        others => X"00000000" );

    signal clock        : std_logic := '0';
    signal reset        : std_logic;
    signal done         : boolean := false;

    signal cpu_req      : t_mem_req_32;
    signal cpu_resp     : t_mem_resp_32;
    signal dma_req      : t_mem_req_32 := c_mem_req_32_init;
    signal dma_resp     : t_mem_resp_32;
    signal mem_req      : t_mem_req_32;
    signal mem_resp     : t_mem_resp_32 := c_mem_resp_32_init;
    signal io_req       : t_io_req;
    signal io_resp      : t_io_resp := c_io_resp_init;
    signal accept_ok    : std_logic := '0';
begin
    clock <= not clock after 5 ns when not done;
    reset <= '1', '0' after 100 ns;

    i_cpu: entity work.rvlite_wrapper
    generic map (
        g_forwarding   => g_forwarding,
        g_gprf_ram     => "block",
        g_start_addr   => X"00000000",
        g_bootrom      => false,
        g_line_icache  => true,
        g_dcache       => true,
        g_field_engine => true,
        g_fe_word      => 32,
        g_tag_d        => c_tag_d )
    port map (
        clock       => clock,
        reset       => reset,
        irq_i       => '0',
        io_req      => io_req,
        io_resp     => io_resp,
        io_busy     => open,
        mem_req     => cpu_req,
        mem_resp    => cpu_resp,
        snoop_req   => mem_req,
        snoop_resp  => mem_resp );

    i_arb: entity work.mem_bus_arbiter_pri_32
    generic map (
        g_registered => false,
        g_ports      => 2 )
    port map (
        clock        => clock,
        reset        => reset,
        reqs(0)      => dma_req,
        reqs(1)      => cpu_req,
        resps(0)     => dma_resp,
        resps(1)     => cpu_resp,
        req          => mem_req,
        resp         => mem_resp );

    -- rack is combinational, as in the DDR controllers
    mem_resp.rack     <= mem_req.request and accept_ok;
    mem_resp.rack_tag <= mem_req.tag when mem_req.request = '1' and accept_ok = '1' else X"00";

    process(clock)
        constant c_depth : natural := 64;
        variable s1, s2  : positive := 7;
        variable r       : real;
        variable now_c   : natural := 0;

        -- memory and read queue
        variable mem     : t_word_array(0 to c_words-1) := c_program;
        variable q_tag   : t_word_array(0 to c_depth-1);
        variable q_data  : t_word_array(0 to c_depth-1);
        variable q_due   : t_nat_array(0 to c_depth-1);
        variable wr, rd, cnt, last : natural := 0;
        variable w       : natural;

        variable dma_on  : boolean := false;
        variable dmas    : natural := 0;
        variable io_wait : natural := 0;
        variable io_read : boolean := false;
        variable reads   : unsigned(7 downto 0) := (others => '0');
        variable rounds  : natural := 0;
        variable errors  : natural := 0;

        procedure check(index : natural; what : string) is
            variable n : integer;
        begin
            n := to_integer(signed(mem(c_results/4 + index)));
            if n /= 0 then
                errors := errors + 1;
                report integer'image(n) & " " & what severity error;
            end if;
        end procedure;
    begin
        if rising_edge(clock) and reset = '0' and not done then
            now_c := now_c + 1;

            ---------------- memory ----------------
            if mem_resp.rack = '1' then
                assert mem_req.address(25 downto 12) = 0 report "address out of range" severity failure;
                w := to_integer(mem_req.address(11 downto 2));
                if mem_req.read_writen = '0' then
                    for i in 0 to 3 loop
                        if mem_req.byte_en(i) = '1' then
                            mem(w)(8*i+7 downto 8*i) := mem_req.data(8*i+7 downto 8*i);
                        end if;
                    end loop;
                    if mem_req.tag = c_tag_d and w >= c_results/4 then
                        dma_on := w = c_results/4 + 6;  -- start of part 2; any result ends it
                        if w = c_results/4 + 5 then
                            rounds := rounds + 1;
                        end if;
                    end if;
                else
                    q_tag(wr)(7 downto 0) := mem_req.tag;
                    q_data(wr) := mem(w);
                    uniform(s1, s2, r);
                    if now_c + 6 + integer(r * 10.0) > last then
                        last := now_c + 6 + integer(r * 10.0);
                    else
                        last := last + 1;
                    end if;
                    q_due(wr) := last;
                    wr := (wr + 1) mod c_depth;
                    cnt := cnt + 1;
                    assert cnt < c_depth report "memory model overflow" severity failure;
                end if;
            end if;
            mem_resp.dack_tag <= X"00";
            if cnt > 0 and q_due(rd) <= now_c then
                mem_resp.dack_tag <= q_tag(rd)(7 downto 0);
                mem_resp.data     <= q_data(rd);
                rd := (rd + 1) mod c_depth;
                cnt := cnt - 1;
            end if;
            uniform(s1, s2, r);
            if r < 0.7 then accept_ok <= '1'; else accept_ok <= '0'; end if;

            ---------------- DMA master ----------------
            -- writes the last word of one of nine lines; the ninth also holds the words of the program
            if dma_resp.rack = '1' and dma_resp.rack_tag = c_tag_dma then
                dma_req.request <= '0';
                dmas := dmas + 1;
            elsif dma_req.request = '0' and dma_on then
                uniform(s1, s2, r);
                if r < g_dma_rate then
                    uniform(s1, s2, r);
                    dma_req.tag         <= c_tag_dma;
                    dma_req.request     <= '1';
                    dma_req.read_writen <= '0';
                    dma_req.address     <= to_unsigned(c_dma_base + 28 + 32 * integer(floor(r * 9.0)), 26);
                    dma_req.byte_en     <= "1111";
                    dma_req.data        <= std_logic_vector(to_unsigned(now_c, 32));
                end if;
            end if;

            ---------------- I/O: a register that counts its reads ----------------
            io_resp <= c_io_resp_init;
            if io_req.read = '1' or io_req.write = '1' then
                uniform(s1, s2, r);
                io_wait := 1 + integer(r * 5.0);
                io_read := io_req.read = '1';
            elsif io_wait > 0 then
                io_wait := io_wait - 1;
                if io_wait = 0 then
                    io_resp.ack <= '1';
                    if io_read then
                        io_resp.data <= std_logic_vector(reads);
                        reads := reads + 1;
                    end if;
                end if;
            end if;

            ---------------- outcome ----------------
            -- the second round is stored without DMA writes
            if rounds = 2 then
                check(0, "stores lost after a jump");
                check(1, "loads lost after a jump");
                check(2, "CSR writes lost after a jump");
                check(3, "I/O reads repeated while the field engine was busy");
                check(4, "field engine commands repeated while the data port was busy");
                report "cycles " & integer'image(now_c) & ", DMA writes " & integer'image(dmas) &
                       ", I/O reads " & integer'image(to_integer(reads)) & ", kinds of errors " & integer'image(errors);
                if dmas = 0 or reads = 0 then
                    report "FAIL: no DMA writes or no I/O reads" severity error;
                elsif errors = 0 then
                    report "PASS";
                else
                    report "FAIL" severity error;
                end if;
                done <= true;
            elsif now_c = g_max_cycles then
                report "FAIL: the program did not end" severity error;
                done <= true;
            end if;
        end if;
    end process;
end architecture;
