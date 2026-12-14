-- Checks what memreq_halfrate2 hands the DDR2 controller, also when the hold check
-- on the sys_clock -> half_clock crossing is violated (#1173).
-- Run it with run_memreq_halfrate2.sh.
--
-- Two masters behind the combinational priority arbiter present requests in the
-- sys_clock (1x) domain; their registers switch 0.3 ns after the 1x edge. A
-- controller model in the half_clock (2x) domain answers rack combinationally,
-- like ddr2_ctrl_logic, and refuses requests at random (bank busy). g_skew delays
-- every 2x edge against the 1x edge: 0 ns is correct timing, 1 ns makes the
-- 2x register capture the new value at the coincident edge, which is what a hold
-- violation does.
--
-- Checked: every request the controller executes is one a master presented,
-- with its own tag, address and data; the controller executes each request
-- exactly once; every master gets rack exactly for the request that was executed;
-- read data reaches the right master.
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use ieee.math_real.all;
use work.mem_bus_pkg.all;

entity tb_memreq_halfrate2 is
generic (
    g_skew   : time := 0 ns;
    g_cycles : natural := 20000 );
end entity;

architecture tb of tb_memreq_halfrate2 is
    signal clk1x, clk2x : std_logic := '0';
    signal clk1b : std_logic := '0';
    signal clk2b, clk2s : std_logic := '1'; -- rising edges at 10, 20, 30 ns: every other one with clk1b
    signal stop         : boolean := false;
    signal reset_1x     : std_logic := '1';
    signal toggle_r_2x  : std_logic := '0';
    signal phase_out    : std_logic;

    signal reqs         : t_mem_req_32_array(0 to 1) := (others => c_mem_req_32_init);
    signal resps        : t_mem_resp_32_array(0 to 1);
    signal req_1x       : t_mem_req_32;
    signal resp_1x      : t_mem_resp_32;
    signal req_2x       : t_mem_req_32;
    signal resp_2x      : t_mem_resp_32 := c_mem_resp_32_init;
    signal inh_2x       : std_logic;

    signal ready        : std_logic := '1';
    signal running      : boolean := false;

    type t_tags is array(0 to 1) of std_logic_vector(7 downto 0);
    constant c_tags : t_tags := (X"21", X"20");

    -- what each master believes was accepted, and what the controller executed
    type t_entry is record
        address : unsigned(25 downto 0);
        data    : std_logic_vector(31 downto 0);
        rwn     : std_logic;
    end record;
    type t_log is array(0 to 99999) of t_entry;
    type t_logs is array(0 to 1) of t_log;
    shared variable acc, exe : t_logs;
    type t_counts is array(0 to 1) of natural;
    shared variable n_acc, n_exe, n_rd_ok, n_rd_bad, n_foreign : t_counts := (others => 0);
    shared variable n_unknown_tag : natural := 0;

    function rdata_of(a : unsigned(25 downto 0)) return std_logic_vector is
    begin
        return std_logic_vector(resize(a, 32) xor X"A5A5A5A5");
    end function;

    function tag_index(t : std_logic_vector(7 downto 0)) return integer is
    begin
        if t = c_tags(0) then return 0; elsif t = c_tags(1) then return 1; end if;
        return -1;
    end function;
begin
    -- Both clocks change in the same delta cycle, so every register samples the
    -- value from before the edge: ideal timing. Once toggle is in phase, the 2x
    -- edges move g_skew later, so 2x registers sample what the 1x registers
    -- have just switched to at the coincident edge: a hold violation.
    clk1b <= not clk1b after 10 ns when not stop;
    clk2b <= not clk2b after 5 ns when not stop;
    clk2s <= transport clk2b after g_skew;
    p_clk: process(clk1b, clk2b, clk2s)
    begin
        clk1x <= clk1b;
        if running then
            clk2x <= clk2s;
        else
            clk2x <= clk2b;
        end if;
    end process;

    i_arb: entity work.mem_bus_arbiter_pri_32
    generic map ( g_ports => 2 )
    port map (
        clock => clk1x,
        reset => reset_1x,
        reqs  => reqs,
        resps => resps,
        req   => req_1x,
        resp  => resp_1x );

    i_bridge: entity work.memreq_halfrate2
    port map (
        clock_1x    => clk1x,
        clock_2x    => clk2x,
        reset_1x    => reset_1x,
        phase_out   => phase_out,
        toggle_r_2x => toggle_r_2x,
        inhibit_1x  => '0',
        mem_req_1x  => req_1x,
        mem_resp_1x => resp_1x,
        inhibit_2x  => inh_2x,
        mem_req_2x  => req_2x,
        mem_resp_2x => resp_2x );

    -- Bring toggle into phase, as ddr2_ctrl does with toggle_reset
    p_phase: process
    begin
        wait for 100 ns;
        -- busy powers up as '0' in the FPGA; here it would stay 'U' until the first request
        <<signal i_bridge.busy : std_logic>> <= force '0';
        wait for 100 ns;
        <<signal i_bridge.busy : std_logic>> <= release;
        for attempt in 1 to 4 loop
            wait until rising_edge(clk2x);
            toggle_r_2x <= '1';
            wait until rising_edge(clk2x);
            toggle_r_2x <= '0';
            for i in 1 to 20 loop
                wait until rising_edge(clk1x);
            end loop;
            exit when phase_out = '1';
        end loop;
        assert phase_out = '1' report "toggle not in phase" severity failure;
        reset_1x <= '0';
        running <= true;
        wait;
    end process;

    -- Controller model: rack in the same cycle, like ddr2_ctrl_logic; random refusals
    resp_2x.rack     <= '1' when req_2x.request = '1' and ready = '1' else '0';
    resp_2x.rack_tag <= req_2x.tag when req_2x.request = '1' and ready = '1' else X"00";

    p_ctrl: process
        variable s1, s2 : positive := 7;
        variable r : real;
        variable i : integer;
        type t_pipe is array(0 to 3) of t_mem_resp_32;
        variable pipe : t_pipe := (others => c_mem_resp_32_init);
    begin
        wait until rising_edge(clk2x);
        -- read data two cycles after acceptance
        resp_2x.dack_tag <= pipe(1).dack_tag;
        resp_2x.data     <= pipe(1).data;
        pipe(1) := pipe(0);
        pipe(0) := c_mem_resp_32_init;
        if req_2x.request = '1' and ready = '1' then
            i := tag_index(req_2x.tag);
            if i < 0 then
                n_unknown_tag := n_unknown_tag + 1;
            else
                exe(i)(n_exe(i)) := (req_2x.address, req_2x.data, req_2x.read_writen);
                n_exe(i) := n_exe(i) + 1;
                if req_2x.read_writen = '1' then
                    pipe(0).dack_tag := req_2x.tag;
                    pipe(0).data := rdata_of(req_2x.address);
                end if;
            end if;
        end if;
        uniform(s1, s2, r);
        if r < 0.3 then ready <= '0'; else ready <= '1'; end if;
    end process;

    g_masters: for m in 0 to 1 generate
        p_master: process
            variable s1 : positive := 11 + m * 101;
            variable s2 : positive := 3 + m * 17;
            variable r : real;
            variable addr : unsigned(25 downto 0) := to_unsigned(16#100000# * (m + 1), 26);
            variable cur : t_mem_req_32 := c_mem_req_32_init;
            variable waiting_read : boolean := false;
            variable want : std_logic_vector(31 downto 0);
        begin
            wait until running;
            while not stop loop
                wait until rising_edge(clk1x);
                if cur.request = '1' and resps(m).rack = '1' and resps(m).rack_tag = c_tags(m) then
                    acc(m)(n_acc(m)) := (cur.address, cur.data, cur.read_writen);
                    n_acc(m) := n_acc(m) + 1;
                    if cur.read_writen = '1' then
                        waiting_read := true;
                        want := rdata_of(cur.address);
                    end if;
                    cur.request := '0';
                end if;
                if waiting_read and resps(m).dack_tag = c_tags(m) then
                    if resps(m).data = want then
                        n_rd_ok(m) := n_rd_ok(m) + 1;
                    else
                        n_rd_bad(m) := n_rd_bad(m) + 1;
                    end if;
                    waiting_read := false;
                elsif resps(m).dack_tag /= X"00" and resps(m).dack_tag /= c_tags(0) and resps(m).dack_tag /= c_tags(1) then
                    n_foreign(m) := n_foreign(m) + 1;
                end if;
                if cur.request = '0' and not waiting_read then
                    uniform(s1, s2, r);
                    if r < 0.6 then
                        addr := addr + 4 + to_unsigned(integer(r * 1000.0) * 4, 26);
                        cur.request     := '1';
                        cur.tag         := c_tags(m);
                        cur.address     := addr;
                        uniform(s1, s2, r);
                        if r < 0.5 then cur.read_writen := '1'; else cur.read_writen := '0'; end if;
                        cur.data        := std_logic_vector(resize(addr, 32)) xor X"0F0F0000";
                        cur.byte_en     := "1111";
                    end if;
                end if;
                -- Different paths, different delays: request, tag and address
                -- switch 0.3 ns after the 1x edge, data and direction 1.5 ns after.
                reqs(m).request     <= cur.request after 300 ps;
                reqs(m).tag         <= cur.tag after 300 ps;
                reqs(m).address     <= cur.address after 300 ps;
                reqs(m).byte_en     <= cur.byte_en after 300 ps;
                reqs(m).data        <= cur.data after 1500 ps;
                reqs(m).read_writen <= cur.read_writen after 1500 ps;
            end loop;
            wait;
        end process;
    end generate;

    p_main: process
        variable errors : natural := 0;
        variable n : natural;
    begin
        wait until running;
        for i in 1 to g_cycles loop
            wait until rising_edge(clk1x);
        end loop;
        stop <= true;
        wait for 50 ns;
        for m in 0 to 1 loop
            n := n_acc(m);
            if n_exe(m) < n then n := n_exe(m); end if;
            for k in 0 to n - 1 loop
                if acc(m)(k) /= exe(m)(k) then
                    if errors < 10 then
                        report "master " & integer'image(m) & " request " & integer'image(k) &
                               ": accepted " & to_hstring(acc(m)(k).address) & " " & std_logic'image(acc(m)(k).rwn) &
                               ", executed " & to_hstring(exe(m)(k).address) & " " & std_logic'image(exe(m)(k).rwn);
                    end if;
                    errors := errors + 1;
                end if;
            end loop;
            report "master " & integer'image(m) & ": accepted " & integer'image(n_acc(m)) &
                   ", executed " & integer'image(n_exe(m)) & ", reads ok " & integer'image(n_rd_ok(m)) &
                   ", reads bad " & integer'image(n_rd_bad(m));
            if n_acc(m) /= n_exe(m) or n_acc(m) < g_cycles / 20 then
                errors := errors + 1;
            end if;
            errors := errors + n_rd_bad(m) + n_foreign(m);
        end loop;
        errors := errors + n_unknown_tag;
        report "unknown tags " & integer'image(n_unknown_tag) & ", foreign dack " & integer'image(n_foreign(0)) & "/" & integer'image(n_foreign(1));
        report "skew " & time'image(g_skew) & ": " & integer'image(errors) & " errors";
        assert errors = 0 report "memreq_halfrate2 failed" severity failure;
        wait;
    end process;
end architecture;
