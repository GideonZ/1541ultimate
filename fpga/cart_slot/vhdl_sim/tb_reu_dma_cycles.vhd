--------------------------------------------------------------------------------
-- Counts the cycles a transfer of the REU takes away from the CPU.
--
-- The REU, the bus master and the slot timing are the real ones. The C64 and the
-- REU memory are reduced to what answers them. A cycle counts as taken when DMA
-- is low at the rising edge of PHI2. The C64's accesses to the registers come
-- with the I/O event at the end of their cycle, as from the slot slave.
--
-- A 17xx takes one cycle for each byte, in every mode. A verify that fails takes
-- one more, unless it fails on the last byte. It takes the first of them right
-- after the cycle of the command, or of the write to $FF00 it waited for.
--
-- After a verify the registers are read as well. A 17xx has stepped past the
-- byte that differs and has counted it. On the last byte it reports the end of
-- the block too; on the one before, it does so if the last one is equal.
--------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

library work;
use work.dma_bus_pkg.all;
use work.mem_bus_pkg.all;
use work.slot_bus_pkg.all;

entity tb_reu_dma_cycles is
end entity;

architecture test of tb_reu_dma_cycles is
    constant c_tag      : std_logic_vector(7 downto 0) := X"10";
    constant c_length   : natural := 16;

    signal clock        : std_logic := '0';
    signal reset        : std_logic := '1';
    signal finished     : boolean := false;

    signal phi2         : std_logic := '0';
    signal slot_req     : t_slot_req := c_slot_req_init;
    signal slot_resp    : t_slot_resp;
    signal mem_req      : t_mem_req;
    signal mem_resp     : t_mem_resp := c_mem_resp_init;
    signal dma_req      : t_dma_req;
    signal dma_resp     : t_dma_resp;
    signal dma_reqs     : t_dma_req_array(0 to 2) := (others => c_dma_req_init);
    signal dma_resps    : t_dma_resp_array(0 to 2);
    signal reu_dma_n    : std_logic;
    signal dma_n        : std_logic;

    signal phi2_tick    : std_logic;
    signal phi2_recovered : std_logic;
    signal dma_data_out : std_logic;
    signal vic_cycle    : std_logic;
    signal prepare_dma  : std_logic;
    signal do_sample_addr : std_logic;
    signal do_sample_io   : std_logic;
    signal do_io_event  : std_logic;

    signal address_out  : std_logic_vector(15 downto 0);
    signal data_in      : std_logic_vector(7 downto 0);

    -- the byte of the REU, counted from the start of the transfer, that differs from the C64's
    signal differs_at   : integer := -1;
    signal differs_too  : integer := -1;
    signal write_ff00   : std_logic := '0';
    signal taken        : natural := 0;
    signal mem_pipe     : std_logic_vector(3 downto 0) := (others => '0');
    signal mem_busy     : std_logic := '0';
begin
    clock <= not clock after 10 ns when not finished;

    -- 51 clocks to a cycle: 980 kHz
    process
    begin
        while not finished loop
            phi2 <= '1'; wait for 500 ns;
            phi2 <= '0'; wait for 520 ns;
        end loop;
        wait;
    end process;

    i_timing: entity work.slot_timing
    generic map (
        g_frequency     => 50_000_000 )
    port map (
        clock           => clock,
        reset           => reset,
        PHI2            => phi2,
        BA              => '1',
        serve_vic       => '0',
        serve_enable    => '0',
        serve_inhibit   => '0',
        timing_phi2     => "1001",
        timing_phi1     => "1001",
        edge_recover    => '1',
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
    port map (
        clock           => clock,
        reset           => reset,
        DMAn            => dma_n,
        BA              => '1',
        RWn_in          => '1',
        RWn_out         => open,
        RWn_tri         => open,
        ADDRESS_out     => address_out,
        ADDRESS_tri_h   => open,
        ADDRESS_tri_l   => open,
        DATA_in         => data_in,
        DATA_out        => open,
        DATA_tri        => open,
        vic_cycle       => vic_cycle,
        dma_data_out    => dma_data_out,
        phi2_recovered  => phi2_recovered,
        phi2_tick       => phi2_tick,
        prepare_dma     => prepare_dma,
        do_sample_addr  => do_sample_addr,
        do_sample_io    => do_sample_io,
        do_io_event     => do_io_event,
        reu_dma_n       => reu_dma_n,
        cmd_if_freeze   => '0',
        dma_req         => dma_req,
        dma_resp        => dma_resp,
        stop_cond       => "00",
        c64_stop        => '0',
        c64_stopped     => open );

    i_reu: entity work.reu
    generic map (
        g_ram_tag       => c_tag,
        g_extended      => false,
        g_no_dma_delay  => false )
    port map (
        clock           => clock,
        reset           => reset,
        slot_req        => slot_req,
        slot_resp       => slot_resp,
        write_ff00      => write_ff00,
        phi2_tick       => do_io_event,
        reu_dma_n       => reu_dma_n,
        size_ctrl       => "111",
        enable          => '1',
        inhibit         => '0',
        mem_req         => mem_req,
        mem_resp        => mem_resp,
        dma_req         => dma_reqs(1),
        dma_resp        => dma_resps(1) );

    -- as in the slot server, where the REU is the second of three
    i_dma_arb: entity work.dma_bus_arbiter_pri
    generic map (
        g_ports     => 3 )
    port map (
        clock       => clock,
        reset       => reset,
        reqs        => dma_reqs,
        resps       => dma_resps,
        req         => dma_req,
        resp        => dma_resp );

    -- The C64 holds the low byte of the address in every cell.
    data_in <= address_out(7 downto 0);

    -- The REU holds the same, but for the one byte that is to differ. It
    -- acknowledges a request at once and has the data three clocks later.
    process(clock)
    begin
        if rising_edge(clock) then
            mem_resp.rack     <= '0';
            mem_resp.rack_tag <= X"00";
            mem_resp.dack_tag <= X"00";
            mem_pipe <= mem_pipe(2 downto 0) & '0';
            if mem_req.request = '1' and mem_busy = '0' then
                mem_resp.rack     <= '1';
                mem_resp.rack_tag <= c_tag;
                mem_busy          <= '1';
                if mem_req.read_writen = '1' then
                    mem_pipe(0) <= '1';
                    if (differs_at >= 0 and to_integer(mem_req.address(7 downto 0)) = differs_at) or
                       (differs_too >= 0 and to_integer(mem_req.address(7 downto 0)) = differs_too) then
                        mem_resp.data <= X"EE";
                    else
                        mem_resp.data <= std_logic_vector(mem_req.address(7 downto 0));
                    end if;
                end if;
            elsif mem_req.request = '0' then
                mem_busy <= '0';
            end if;
            if mem_pipe(3) = '1' then
                mem_resp.dack_tag <= c_tag;
            end if;
        end if;
    end process;

    process(phi2)
    begin
        if rising_edge(phi2) and dma_n = '0' then
            taken <= taken + 1;
        end if;
    end process;

    p_test: process
        variable failures : natural := 0;

        procedure io_write(reg : natural; data : std_logic_vector(7 downto 0)) is
        begin
            wait until rising_edge(phi2);
            slot_req.io_address <= to_unsigned(16#DF00# + reg, 16);
            slot_req.data       <= data;
            wait until do_io_event = '1';
            slot_req.io_write   <= '1';
            wait until do_io_event = '0';
            slot_req.io_write   <= '0';
        end procedure;

        procedure io_read(reg : natural; data : out std_logic_vector(7 downto 0)) is
        begin
            wait until rising_edge(phi2);
            slot_req.bus_address <= to_unsigned(16#DF00# + reg, 16);
            slot_req.io_address  <= to_unsigned(16#DF00# + reg, 16);
            wait until do_io_event = '1';
            data := slot_resp.data;
            slot_req.io_read    <= '1';
            wait until do_io_event = '0';
            slot_req.io_read    <= '0';
        end procedure;

        procedure expect(name : string; what : string; reg : natural; expected : std_logic_vector(7 downto 0)) is
            variable data : std_logic_vector(7 downto 0);
        begin
            io_read(reg, data);
            if data /= expected then
                report name & ": " & what & " reads " & to_hstring(data) & ", expected " & to_hstring(expected) severity error;
                failures := failures + 1;
            end if;
        end procedure;

        -- what the registers hold after a verify of c_length bytes from $1000 and $000000
        procedure after_verify(name : string; status : std_logic_vector(7 downto 0); stepped : natural; left : natural) is
        begin
            expect(name, "status",          0, status);
            expect(name, "command",         1, X"13");
            expect(name, "C64 address low", 2, std_logic_vector(to_unsigned(stepped, 8)));
            expect(name, "C64 address high",3, X"10");
            expect(name, "REU address low", 4, std_logic_vector(to_unsigned(stepped, 8)));
            expect(name, "length low",      7, std_logic_vector(to_unsigned(left, 8)));
            expect(name, "length high",     8, X"00");
        end procedure;

        procedure transfer(name : string; mode : std_logic_vector(1 downto 0); differs : integer; expected : natural;
                           too : integer := -1; by_ff00 : boolean := false) is
            variable before : natural;
            variable waited : natural := 0;
        begin
            differs_at <= differs;
            differs_too <= too;
            io_write(2, X"00");     -- C64 address $1000
            io_write(3, X"10");
            io_write(4, X"00");     -- REU address $000000
            io_write(5, X"00");
            io_write(6, X"00");
            io_write(7, std_logic_vector(to_unsigned(c_length, 8)));
            io_write(8, X"00");
            before := taken;
            if by_ff00 then
                io_write(1, "100000" & mode);   -- execute with the next write to $FF00
                before := taken;
                wait until rising_edge(phi2);
                wait until do_io_event = '1';
                write_ff00 <= '1';
                wait until do_io_event = '0';
                write_ff00 <= '0';
            else
                io_write(1, "100100" & mode);   -- execute, without waiting for $FF00
            end if;
            -- the cycles from the command to the first one the transfer takes
            loop
                wait until rising_edge(phi2);
                waited := waited + 1;
                exit when dma_n = '0' or waited = 8;
            end loop;
            if waited /= 1 then
                report name & ": starts in cycle " & integer'image(waited) & " after the command, expected 1" severity error;
                failures := failures + 1;
            end if;
            for i in 1 to 2 * c_length + 8 loop
                wait until rising_edge(phi2);
            end loop;
            assert dma_n = '1' report name & ": DMA is still low" severity failure;
            if taken - before = expected then
                report name & ": " & integer'image(taken - before) & " cycles";
            else
                report name & ": " & integer'image(taken - before) & " cycles, expected " & integer'image(expected) severity error;
                failures := failures + 1;
            end if;
        end procedure;
    begin
        wait for 3 us;
        reset <= '0';
        wait for 10 us;

        transfer("REU to C64",                   "01", -1, c_length);
        transfer("C64 to REU",                   "00", -1, c_length);
        transfer("swap",                         "10", -1, 2 * c_length);
        transfer("verify, equal",                "11", -1, c_length);
        after_verify("verify, equal",                X"50", c_length, 1);
        transfer("verify, last byte differs",    "11", c_length - 1, c_length);
        after_verify("verify, last byte differs",    X"70", c_length, 1);
        transfer("verify, byte 5 of 16 differs", "11", 5, 6 + 1, by_ff00 => true);
        after_verify("verify, byte 5 of 16 differs", X"30", 6, c_length - 6);
        transfer("verify, the byte before the last differs", "11", c_length - 2, c_length);
        after_verify("verify, the byte before the last differs", X"70", c_length - 1, 1);
        transfer("verify, the last two bytes differ", "11", c_length - 2, c_length, too => c_length - 1);
        after_verify("verify, the last two bytes differ", X"30", c_length - 1, 1);

        assert failures = 0 report integer'image(failures) & " difference(s) from a 17xx" severity failure;
        report "all transfers start in the cycle, take the cycles and leave the registers of a 17xx";
        finished <= true;
        wait;
    end process;
end architecture;
