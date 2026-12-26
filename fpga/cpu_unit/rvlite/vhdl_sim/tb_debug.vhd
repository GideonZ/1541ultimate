--------------------------------------------------------------------------------
-- Gideon's Logic B.V. - Copyright 2026
--
-- Description: Test of the debug functions of the CPU, through the debug module
--              interface. It runs ../test/debugtest.s, which computes a signature
--              from loads, stores, calls, traps, interrupts and modified code.
--
--              First the program runs undisturbed. After directed tests of each
--              debug function, it runs again while the core is halted, stepped
--              and inspected at random moments. The signature, and the number of
--              writes to an I/O register, may not change.
--------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use ieee.math_real.all;

library work;
use work.core_pkg.all;
use work.mem_bus_pkg.all;
use work.io_bus_pkg.all;
use work.tl_string_util_pkg.all;

entity tb_debug is
generic (
    g_dcache     : boolean := true;
    g_forwarding : boolean := false;
    g_seed       : positive := 1;
    g_disturb    : natural := 1500 );
end entity;

architecture test of tb_debug is
    type t_words is array(natural range <>) of std_logic_vector(31 downto 0);
    constant c_program : t_words := ( -- output of ../test/debugtest.s
        X"0580006F", X"00000000", X"00000000", X"00000000",
        X"34029073", X"342022F3", X"0202C263", X"341022F3",
        X"00428293", X"34129073", X"70402283", X"00128293",
        X"70502223", X"340022F3", X"30200073", X"100002B7",
        X"00028023", X"70802283", X"00128293", X"70502423",
        X"340022F3", X"30200073", X"00002137", X"01000293",
        X"30529073", X"10000D37", X"70002223", X"70002423",
        X"71400293", X"70502823", X"000012B7", X"80028293",
        X"30429073", X"30046073", X"12345437", X"67840413",
        X"03C00493", X"00001937", X"00040513", X"0CC000EF",
        X"00050413", X"07C47313", X"01230333", X"00832023",
        X"009300A3", X"00032383", X"00740433", X"00134383",
        X"00744433", X"70802023", X"70201383", X"40740433",
        X"71002283", X"0082A023", X"00000073", X"0074F313",
        X"00031463", X"00000000", X"009D0223", X"00000297",
        X"0D428293", X"0002A303", X"001003B7", X"00730333",
        X"0200006F", X"00000013", X"00000013", X"00000013",
        X"00000013", X"00000013", X"00000013", X"00000013",
        X"0000100F", X"09C000EF", X"0062A023", X"00000013",
        X"00000013", X"00000013", X"00CD4383", X"0000100F",
        X"080000EF", X"01C40433", X"FFF48493", X"F40496E3",
        X"70402283", X"00540433", X"70802623", X"30047073",
        X"008D0423", X"0000006F", X"FF010113", X"00112023",
        X"01312223", X"00050993", X"00D51593", X"00B54533",
        X"01155593", X"00B54533", X"00551593", X"00B54533",
        X"34051073", X"00157593", X"00058463", X"018000EF",
        X"01350533", X"00412983", X"00012083", X"01010113",
        X"00008067", X"12350513", X"00008067", X"00000013",
        X"00000E13", X"00008067", X"00000000", X"00000000",
        X"00000000", X"00000000" );

    -- addresses in the program
    constant c_trap     : natural := 16#010#;
    constant c_irq      : natural := 16#03C#;
    constant c_loop     : natural := 16#098#;
    constant c_watched  : natural := 16#0C4#;
    constant c_ecall    : natural := 16#0D8#;
    constant c_pointer  : natural := 16#0D4#;
    constant c_stop     : natural := 16#164#;
    constant c_mix      : natural := 16#168#;

    constant c_loops    : natural := 60;
    constant c_signature: std_logic_vector(31 downto 0) := X"A4ECCDAA"; -- calculated independently

    -- debug module registers
    constant c_data0        : natural := 16#04#;
    constant c_dmcontrol    : natural := 16#10#;
    constant c_dmstatus     : natural := 16#11#;
    constant c_abstractcs   : natural := 16#16#;
    constant c_command      : natural := 16#17#;
    constant c_abstractauto : natural := 16#18#;
    constant c_progbuf0     : natural := 16#20#;
    constant c_progbuf1     : natural := 16#21#;

    constant c_dcsr         : natural := 16#7B0#;
    constant c_dpc          : natural := 16#7B1#;
    constant c_tselect      : natural := 16#7A0#;
    constant c_tdata1       : natural := 16#7A1#;
    constant c_tdata2       : natural := 16#7A2#;

    constant c_ebreak       : std_logic_vector(31 downto 0) := X"00100073";
    constant c_fence_i      : std_logic_vector(31 downto 0) := X"0000100F";

    subtype t_word is std_logic_vector(31 downto 0);

    signal clock        : std_logic := '0';
    signal reset        : std_logic := '1';
    signal irq          : std_logic := '0';
    signal io_req       : t_io_req;
    signal io_resp      : t_io_resp := c_io_resp_init;
    signal mem_req      : t_mem_req_32;
    signal mem_resp     : t_mem_resp_32 := c_mem_resp_32_init;
    signal dmi_req      : t_dmi_req := c_dmi_req_init;
    signal dmi_resp     : t_dmi_resp;
    signal io_writes    : natural := 0;
    signal prog_done    : boolean := false;
    signal reload       : boolean := false;
    signal irq_ena      : boolean := true;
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
        g_debug        => true
    )
    port map (
        clock          => clock,
        reset          => reset,
        irq_i          => irq,
        io_req         => io_req,
        io_resp        => io_resp,
        io_busy        => open,
        mem_req        => mem_req,
        mem_resp       => mem_resp,
        snoop_req      => mem_req,
        snoop_resp     => mem_resp,
        dmi_req        => dmi_req,
        dmi_resp       => dmi_resp
    );

    -- I/O with a random delay, and the interrupt source
    p_io: process(clock)
        variable seed1, seed2 : positive := 7 * g_seed;
        variable rnd          : real;
        variable busy         : boolean := false;
        variable timer        : natural := 500;
    begin
        if rising_edge(clock) then
            uniform(seed1, seed2, rnd);
            io_resp <= c_io_resp_init;
            if busy and rnd < 0.3 then
                io_resp.ack <= '1';
                busy := false;
            end if;
            if io_req.read = '1' or io_req.write = '1' then
                busy := true;
            end if;
            if timer = 0 then
                irq   <= '1';
                timer := 200 + integer(rnd * 1000.0);
            elsif irq = '0' and irq_ena then
                timer := timer - 1;
            end if;
            if io_req.write = '1' then
                case to_integer(io_req.address) is
                when 0 => irq <= '0';
                when 4 => io_writes <= io_writes + 1;
                when 8 => prog_done <= true;
                when others => null; -- upper bytes
                end case;
            end if;
            if reload then
                io_writes <= 0;
                prog_done <= false;
                irq       <= '0';
                busy      := false;
            end if;
        end if;
    end process;

    -- Memory, with a random delay in accepting requests, and a fixed latency
    p_mem: process(clock)
        type t_pipe is array(natural range <>) of t_mem_req_32;
        variable seed1, seed2 : positive := 11 * g_seed;
        variable rnd    : real;
        variable mem    : t_words(0 to 4095) := (others => X"00000000");
        variable pipe   : t_pipe(0 to 2) := (others => c_mem_req_32_init);
        variable index  : natural;
        variable init   : boolean := false;
        variable accept : boolean;
    begin
        if rising_edge(clock) then
            if reload or not init then
                mem(c_program'range) := c_program;
                init := true;
            end if;
            mem_resp.dack_tag <= X"00";
            mem_resp.data     <= X"00000000";
            index := to_integer(pipe(2).address(13 downto 2));
            if pipe(2).request = '1' then
                if pipe(2).read_writen = '1' then
                    mem_resp.dack_tag <= pipe(2).tag;
                    mem_resp.data     <= mem(index);
                else
                    for b in 0 to 3 loop
                        if pipe(2).byte_en(b) = '1' then
                            mem(index)(8*b+7 downto 8*b) := pipe(2).data(8*b+7 downto 8*b);
                        end if;
                    end loop;
                end if;
            end if;
            pipe(1 to 2) := pipe(0 to 1);
            pipe(0) := c_mem_req_32_init;
            if mem_req.request = '1' and mem_resp.rack = '1' then
                pipe(0) := mem_req;
            end if;
            uniform(seed1, seed2, rnd);
            mem_resp.rack     <= '0';
            mem_resp.rack_tag <= X"00";
        end if;
        if falling_edge(clock) then -- the request is stable
            if mem_req.request = '1' and rnd < 0.5 then
                mem_resp.rack     <= '1';
                mem_resp.rack_tag <= mem_req.tag;
            end if;
        end if;
    end process;

    p_test: process
        variable seed1, seed2 : positive := 13 * g_seed;
        variable rnd        : real;
        variable v, w       : t_word;
        variable n_halts    : natural := 0;
        variable n_steps    : natural := 0;

        function n2w(n : natural) return t_word is
        begin
            return std_logic_vector(to_unsigned(n, 32));
        end function;

        procedure check(name : string; actual, expected : t_word) is
        begin
            assert actual = expected
                report name & ": expected " & hstr(expected) & ", got " & hstr(actual)
                severity failure;
        end procedure;

        procedure dmi(write : std_logic; address : natural; data : t_word; result : out t_word) is
        begin
            wait until rising_edge(clock);
            dmi_req.request <= '1';
            dmi_req.write   <= write;
            dmi_req.address <= std_logic_vector(to_unsigned(address, 7));
            dmi_req.data    <= data;
            wait until rising_edge(clock);
            dmi_req.request <= '0';
            wait until rising_edge(clock) and dmi_resp.ack = '1' for 1 us;
            assert dmi_resp.ack = '1' report "No reply on DMI" severity failure;
            result := dmi_resp.data;
        end procedure;

        procedure dm_write(address : natural; data : t_word) is
            variable dummy : t_word;
        begin
            dmi('1', address, data, dummy);
        end procedure;

        procedure dm_read(address : natural; data : out t_word) is
        begin
            dmi('0', address, X"00000000", data);
        end procedure;

        procedure wait_command(cmderr : natural := 0) is
            variable cs : t_word;
        begin
            for i in 0 to 1000 loop
                dm_read(c_abstractcs, cs);
                exit when cs(12) = '0';
            end loop;
            assert cs(12) = '0' report "Command does not complete" severity failure;
            assert to_integer(unsigned(cs(10 downto 8))) = cmderr
                report "cmderr: " & hstr(cs) & ", expected " & integer'image(cmderr) severity failure;
            if cmderr /= 0 then
                dm_write(c_abstractcs, X"00000700");
            end if;
        end procedure;

        procedure command(cmd : t_word; cmderr : natural := 0) is
        begin
            dm_write(c_command, cmd);
            wait_command(cmderr);
        end procedure;

        procedure reg_read(nr : natural; data : out t_word; postexec : natural := 0) is
        begin
            command(std_logic_vector(X"00221000" + to_unsigned(nr, 32) + shift_left(to_unsigned(postexec, 32), 18)));
            dm_read(c_data0, data);
        end procedure;

        procedure reg_write(nr : natural; data : t_word; postexec : natural := 0) is
        begin
            dm_write(c_data0, data);
            command(std_logic_vector(X"00231000" + to_unsigned(nr, 32) + shift_left(to_unsigned(postexec, 32), 18)));
        end procedure;

        procedure exec(inst0 : t_word; inst1 : t_word := c_ebreak; cmderr : natural := 0) is
        begin
            dm_write(c_progbuf0, inst0);
            dm_write(c_progbuf1, inst1);
            command(X"00240000", cmderr);
        end procedure;

        -- The next ones use s0 and s1, and restore them, as a debugger does
        procedure csr_read(nr : natural; data : out t_word) is
            variable s0 : t_word;
        begin
            reg_read(8, s0);
            exec(std_logic_vector(to_unsigned(nr, 12)) & X"02473"); -- csrr s0, nr
            reg_read(8, data);
            reg_write(8, s0);
        end procedure;

        procedure csr_write(nr : natural; data : t_word) is
            variable s0 : t_word;
        begin
            reg_read(8, s0);
            dm_write(c_progbuf0, std_logic_vector(to_unsigned(nr, 12)) & X"41073"); -- csrw nr, s0
            dm_write(c_progbuf1, c_ebreak);
            reg_write(8, data, 1);
            reg_write(8, s0);
        end procedure;

        procedure mem_read(address : natural; data : out t_word) is
            variable s0 : t_word;
        begin
            reg_read(8, s0);
            dm_write(c_progbuf0, X"00042403"); -- lw s0, 0(s0)
            dm_write(c_progbuf1, c_ebreak);
            reg_write(8, n2w(address), 1);
            reg_read(8, data);
            reg_write(8, s0);
        end procedure;

        procedure mem_write(address : natural; data : t_word) is
            variable s0, s1 : t_word;
        begin
            reg_read(8, s0);
            reg_read(9, s1);
            dm_write(c_progbuf0, X"00942023"); -- sw s1, 0(s0)
            dm_write(c_progbuf1, c_ebreak);
            reg_write(9, data);
            reg_write(8, n2w(address), 1);
            reg_write(8, s0);
            reg_write(9, s1);
        end procedure;

        procedure wait_halted is
            variable st : t_word;
        begin
            for i in 0 to 20000 loop
                dm_read(c_dmstatus, st);
                exit when st(9) = '1';
            end loop;
            assert st(9 downto 8) = "11" and st(11 downto 10) = "00"
                report "Core does not halt" severity failure;
        end procedure;

        procedure halt is
        begin
            dm_write(c_dmcontrol, X"80000001");
            wait_halted;
            dm_write(c_dmcontrol, X"00000001");
        end procedure;

        procedure resume is
            variable st : t_word;
        begin
            dm_write(c_dmcontrol, X"40000001");
            for i in 0 to 1000 loop
                dm_read(c_dmstatus, st);
                exit when st(17) = '1';
            end loop;
            assert st(17 downto 16) = "11" report "Core does not resume" severity failure;
        end procedure;

        procedure check_stop(name : string; cause, pc : natural) is
            variable d : t_word;
        begin
            wait_halted;
            csr_read(c_dcsr, d);
            assert to_integer(unsigned(d(8 downto 6))) = cause
                report name & ": wrong cause, dcsr = " & hstr(d) severity failure;
            csr_read(c_dpc, d);
            check(name & ": dpc", d, n2w(pc));
        end procedure;

        procedure do_step is
        begin
            resume;
            wait_halted;
        end procedure;

        procedure restart(resethalt : boolean) is
            variable st : t_word;
        begin
            if resethalt then
                dm_write(c_dmcontrol, X"0000000B");
            else
                dm_write(c_dmcontrol, X"00000007");
            end if;
            for i in 1 to 20 loop -- memory accesses complete
                wait until rising_edge(clock);
            end loop;
            reload <= true;
            wait until rising_edge(clock);
            reload <= false;
            dm_write(c_dmcontrol, X"00000001");
            dm_read(c_dmstatus, st);
            assert st(19 downto 18) = "11" report "havereset not set" severity failure;
            dm_write(c_dmcontrol, X"10000001");
            dm_read(c_dmstatus, st);
            assert st(19 downto 18) = "00" report "havereset not cleared" severity failure;
        end procedure;

        procedure wait_program is
        begin
            if not prog_done then
                wait until prog_done for 20 ms;
            end if;
            assert prog_done report "Program does not complete" severity failure;
            wait for 1 us;
        end procedure;

        procedure check_result(name : string) is
            variable d : t_word;
        begin
            halt;
            mem_read(16#70C#, d);
            check(name & ": signature", d, c_signature);
            check(name & ": I/O writes", n2w(io_writes), n2w(c_loops));
        end procedure;
    begin
        -- Reference run; the debug module is not active
        wait until reset = '0';
        wait_program;
        check("I/O writes", n2w(io_writes), n2w(c_loops));
        dm_read(c_dmstatus, v);
        check("dmstatus", v and X"0040FFFF", X"00400CA2");
        dm_write(c_dmcontrol, X"00000001");

        command(X"00221008", 4); -- not halted
        halt;
        check_stop("halt", 3, c_stop);
        mem_read(16#70C#, v);
        check("signature", v, c_signature);
        mem_read(16#704#, v);
        check("traps", v, n2w(67));
        mem_read(16#708#, v);
        assert unsigned(v) > 3 report "No interrupts" severity failure;
        report "Undisturbed run passed, interrupts: " & hstr(v);

        -- Registers
        for i in 1 to 31 loop
            reg_write(i, n2w(16#01010101# * i));
        end loop;
        for i in 1 to 31 loop
            reg_read(i, v);
            check("register", v, n2w(16#01010101# * i));
        end loop;
        reg_write(0, X"FFFFFFFF");
        reg_read(0, v);
        check("x0", v, X"00000000");

        -- Errors
        csr_write(16#341#, X"00001230");
        csr_read(16#300#, w);
        command(X"00220300", 2);                -- CSR as abstract command
        command(X"00321008", 2);                -- 64 bits
        command(X"02000000", 2);                -- abstract memory access
        exec(X"00000000", c_ebreak, 3);         -- illegal instruction
        exec(X"00000073", c_ebreak, 3);         -- ecall
        exec(X"0000006F", c_ebreak, 3);         -- jump
        exec(X"30200073", c_ebreak, 3);         -- mret
        exec(X"C2202473", c_ebreak, 3);         -- csrr s0, vlenb; does not exist
        exec(X"00140413", X"00148493");         -- implicit ebreak
        exec(c_ebreak, X"00000000");            -- explicit ebreak
        csr_read(16#341#, v);
        check("mepc after exceptions", v, X"00001230");
        csr_read(16#300#, v);
        check("mstatus after exceptions", v, w);
        check_stop("after exceptions", 3, c_stop);

        -- Block of memory with abstractauto
        dm_write(c_progbuf0, X"00942023"); -- sw s1, 0(s0)
        dm_write(c_progbuf1, X"00440413"); -- addi s0, s0, 4
        reg_write(8, X"00001800");
        dm_write(c_data0, X"10000000");
        command(X"00271009"); -- write s1, postexec
        dm_write(c_abstractauto, X"00000001");
        for i in 1 to 40 loop
            dm_write(c_data0, n2w(16#10000000# + i));
            wait_command;
        end loop;
        dm_write(c_abstractauto, X"00000000");
        reg_read(8, v);
        check("block write address", v, n2w(16#1800# + 41 * 4));
        dm_write(c_progbuf0, X"00042483"); -- lw s1, 0(s0)
        reg_write(8, X"00001800", 1);
        dm_write(c_abstractauto, X"00000001");
        command(X"00261009"); -- read s1, postexec
        for i in 0 to 39 loop
            dm_read(c_data0, v);
            check("block read", v, n2w(16#10000000# + i));
            wait_command;
        end loop;
        -- too fast: the command is still busy
        dm_read(c_data0, v);
        dm_read(c_data0, v);
        wait_command(1);
        dm_write(c_abstractauto, X"00000000");

        -- Halt after reset
        restart(true);
        check_stop("reset halt", 5, 0);

        -- Single step
        csr_write(c_dcsr, X"00008004"); -- ebreakm, step
        irq_ena <= false;
        do_step; -- j main
        csr_read(c_dpc, v);
        check("step over jump", v, X"00000058");
        do_step;
        check_stop("step", 4, 16#5C#);

        -- Hardware breakpoint
        csr_write(c_dcsr, X"00008000");
        csr_write(c_tselect, X"00000005"); -- does not exist
        csr_read(c_tselect, v);
        check("tselect", v, X"00000000");
        csr_write(c_tdata2, n2w(c_ecall));
        csr_write(c_tdata1, X"28001044");
        csr_read(c_tdata1, v);
        check("tdata1", v, X"28001044");
        resume;
        check_stop("breakpoint", 2, c_ecall);

        -- Step into a trap
        csr_write(c_tdata1, X"00000000");
        csr_write(c_dcsr, X"00008004");
        do_step;
        check_stop("step over ecall", 4, c_trap);
        csr_write(c_dcsr, X"00008000");

        -- Watchpoints
        csr_write(c_tselect, X"00000001");
        csr_write(c_tdata2, X"00000700");
        csr_write(c_tdata1, X"28001042"); -- store
        mem_read(16#700#, v);
        resume;
        check_stop("watchpoint, store", 2, c_watched);
        mem_read(16#700#, w);
        check("memory before the store", w, v);
        csr_write(c_tdata2, X"00000702");
        csr_write(c_tdata1, X"28001041"); -- load
        resume;
        check_stop("watchpoint, load", 2, c_watched + 4);
        reg_read(8, v);
        mem_read(16#700#, w);
        check("memory after the store", w, v);
        csr_write(c_tdata1, X"00000000");

        -- The address of this store comes from the load directly before it
        csr_write(c_tdata2, X"00000714");
        csr_write(c_tdata1, X"28001043");
        resume;
        check_stop("watchpoint, pointer", 2, c_pointer);
        csr_write(c_tdata1, X"00000000");

        -- Software breakpoint, in code that is in the cache
        mem_read(c_mix, v);
        mem_write(c_mix, c_ebreak);
        exec(c_fence_i, X"0000000F");
        resume;
        check_stop("software breakpoint", 1, c_mix);
        mem_write(c_mix, v);
        exec(c_fence_i, X"0000000F");

        -- Interrupts wait until after a single step
        csr_write(c_tdata2, n2w(c_loop));
        csr_write(c_tdata1, X"28001044");
        resume;
        check_stop("breakpoint 2", 2, c_loop);
        csr_write(c_tdata1, X"00000000");
        csr_write(c_dcsr, X"00008004");
        irq_ena <= true;
        wait until irq = '1';
        do_step;
        check_stop("step with pending interrupt", 4, c_loop + 4);
        csr_write(c_dcsr, X"00008000");
        csr_write(c_tdata2, n2w(c_irq));
        csr_write(c_tdata1, X"28001044");
        resume;
        check_stop("interrupt after step", 2, c_irq);
        csr_write(c_tdata1, X"00000000");
        resume;
        wait_program;
        check_result("directed tests");
        report "Directed tests passed";

        -- Disturb the program at random
        restart(false);
        for i in 1 to g_disturb loop
            exit when prog_done;
            uniform(seed1, seed2, rnd);
            for j in 0 to integer(rnd * 60.0) loop
                wait until rising_edge(clock);
            end loop;
            halt;
            n_halts := n_halts + 1;
            uniform(seed1, seed2, rnd);
            if rnd < 0.2 then
                mem_read(16#1000#, v);
            elsif rnd < 0.3 then
                exec(c_fence_i);
            elsif rnd < 0.4 then -- slow loads and stores; no match
                csr_write(c_tdata2, X"00000001");
                csr_write(c_tdata1, X"28001043");
            elsif rnd < 0.5 then
                csr_write(c_tdata1, X"00000000");
            end if;
            if rnd > 0.6 then
                csr_write(c_dcsr, X"00000004");
                for j in 0 to integer(rnd * 20.0) - 10 loop
                    do_step;
                    n_steps := n_steps + 1;
                end loop;
                csr_write(c_dcsr, X"00000000");
            end if;
            resume;
        end loop;
        wait_program;
        check_result("disturbed");
        assert n_halts > 100 report "Too few halts" severity failure;
        report "tb_debug: test passed, " & integer'image(n_halts) & " halts and " &
               integer'image(n_steps) & " steps";
        done <= true;
        wait;
    end process;
end architecture;
