--------------------------------------------------------------------------------
-- Gideon's Logic B.V. - Copyright 2026
--
-- Description: Direct mapped instruction cache with multi-beat line fills.
--              It sits directly on the memory bus and replaces the combination
--              of 'icache' and the instruction-side 'bus_converter'.
--
--  * The memory side is 32 or 64 bits wide (g_mem_64), so that a line fill
--    uses the native word of the memory controller. Only aligned, full-width
--    beats are requested, so no byte lane rotation is needed on either width.
--  * All beats of a line are requested back to back; the controllers accept
--    new requests while earlier reads are in flight, and return data in order.
--  * The tag and data memories are simple dual-port RAMs (dsram). They are
--    only read in state 'idle' and only written in the other states, so a
--    read and a write never happen in the same cycle. The design therefore
--    does not depend on mixed-port read-during-write behavior, which differs
--    between vendors. Read latency is exactly one clock; the output holds
--    while the read enable is low.
--  * After reset, all tags are cleared (2**(g_size_bits-g_line_bits) cycles),
--    so code reloaded while the CPU is held in reset is never stale.
--  * Addresses below 2**g_cacheable_bits are cached. Other addresses are read
--    from memory one beat at a time, or from the boot ROM port (g_bootrom).
--
--  CPU side protocol (as 'fetch' expects): a request (ena_o = 1) is accepted
--  in a cycle where ena_i = 1. ena_i = 1 also means that dat_i holds the
--  instruction for the last accepted request; it stays valid until the next
--  request is accepted.
--------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

library work;
use work.core_pkg.all;
use work.mem_bus_pkg.all;

entity line_icache is
generic (
    g_size_bits         : natural := 11;    -- 2**11 = 2 KB of instructions
    g_line_bits         : natural := 5;     -- 2**5 = 32 bytes per line
    g_cacheable_bits    : natural := 26;    -- cache addresses below 64 MB, all of the memory bus
    g_mem_64            : boolean := false; -- memory port width 64 (else 32)
    g_tag               : std_logic_vector(7 downto 0) := X"20";
    g_bootrom           : boolean := true;
    g_bootaddr          : std_logic_vector(31 downto 16) := X"8000" );
port (
    clock       : in  std_logic;
    reset       : in  std_logic;

    disable     : in  std_logic := '0';

    -- Pulse: clear all tags. The reply to a request that was accepted before is undefined;
    -- the CPU drops it, because FENCE.I is also a jump.
    flush       : in  std_logic := '0';

    cpu_req     : in  t_imem_req;
    cpu_resp    : out t_imem_resp;

    -- Use the port that matches g_mem_64; the other one is idle.
    mem_req     : out t_mem_req_32;
    mem_resp    : in  t_mem_resp_32 := c_mem_resp_32_init;
    mem_req_64  : out t_mem_req_64;
    mem_resp_64 : in  t_mem_resp_64 := c_mem_resp_64_init;

    bram_req    : out t_bram_req;
    bram_resp   : in  t_bram_resp := (data => (others => '0')) );
end entity;

architecture arch of line_icache is
    function sel(c : boolean; a, b : natural) return natural is
    begin
        if c then return a; end if;
        return b;
    end function;

    constant c_beat_bits    : natural := sel(g_mem_64, 3, 2);      -- bytes per beat (log2)
    constant c_width        : natural := 8 * 2**c_beat_bits;       -- bits per beat
    constant c_beats_bits   : natural := g_line_bits - c_beat_bits; -- beats per line (log2)
    constant c_index_bits   : natural := g_size_bits - g_line_bits; -- lines (log2)
    constant c_word_bits    : natural := g_size_bits - c_beat_bits; -- data RAM depth (log2)
    constant c_tag_width    : natural := g_cacheable_bits - g_size_bits + 1; -- valid & address
    constant c_last_beat    : unsigned(c_beats_bits-1 downto 0) := (others => '1');
    constant c_bus_tag_64   : std_logic_vector(8 downto 0) := '0' & g_tag;

    type t_state is (sweep, idle, fill, boot);
    signal state        : t_state;
    signal st_done      : t_state;   -- state after an access to memory or the boot ROM
    signal outsel_reg   : std_logic; -- 1: output from r_data, 0: from data RAM

    signal r_adr        : std_logic_vector(31 downto 0); -- last accepted request
    signal r_pend       : std_logic;                     -- its lookup is due
    signal r_data       : std_logic_vector(31 downto 0); -- uncached / filled word
    signal r_req        : std_logic;
    signal r_fill       : std_logic;                     -- line fill (else single beat)
    signal r_rcnt       : unsigned(c_beats_bits-1 downto 0); -- next beat to request
    signal r_dcnt       : unsigned(c_beats_bits-1 downto 0); -- next beat to receive
    signal r_sweep      : unsigned(c_index_bits-1 downto 0);
    signal r_flush      : std_logic; -- flush when the fill completes

    signal crit_beat    : unsigned(c_beats_bits-1 downto 0);
    signal cacheable    : std_logic;
    signal is_boot      : std_logic;
    signal hit          : std_logic;
    signal ready        : std_logic;
    signal accept       : std_logic;
    signal ram_read     : std_logic;

    signal rack         : std_logic;
    signal dack         : std_logic;
    signal rdata        : std_logic_vector(c_width-1 downto 0);
    signal rword        : std_logic_vector(31 downto 0); -- addressed half of rdata

    signal tag_rdata    : std_logic_vector(c_tag_width-1 downto 0);
    signal tag_wdata    : std_logic_vector(c_tag_width-1 downto 0);
    signal tag_waddr    : std_logic_vector(c_index_bits-1 downto 0);
    signal tag_write    : std_logic;
    signal tag_lookup   : std_logic_vector(c_tag_width-1 downto 0);

    signal ram_rdata    : std_logic_vector(c_width-1 downto 0);
    signal ram_word     : std_logic_vector(31 downto 0);
    signal ram_waddr    : std_logic_vector(c_word_bits-1 downto 0);
    signal ram_write    : std_logic;
begin
    assert c_beats_bits >= 1
        report "line_icache: a line must hold at least two memory beats" severity failure;
    assert not g_bootrom or unsigned(g_bootaddr(31 downto 16)) >= 2**(g_cacheable_bits-16)
        report "line_icache: the boot ROM must be outside the cacheable range" severity failure;

    -- Both RAMs are read with the CPU address of the new request, as in a
    -- pipelined cache: the result is available in the next cycle.
    ram_read <= cpu_req.ena_o when state = idle else '0';

    i_tag_ram: entity work.dsram
    generic map (
        g_width => c_tag_width,
        g_depth => c_index_bits )
    port map (
        dat_o   => tag_rdata,
        adr_i   => cpu_req.adr_o(g_size_bits-1 downto g_line_bits),
        ena_i   => ram_read,
        dat_w_i => tag_wdata,
        adr_w_i => tag_waddr,
        wre_i   => tag_write,
        clock   => clock );

    i_data_ram: entity work.dsram
    generic map (
        g_width => c_width,
        g_depth => c_word_bits )
    port map (
        dat_o   => ram_rdata,
        adr_i   => cpu_req.adr_o(g_size_bits-1 downto c_beat_bits),
        ena_i   => ram_read,
        dat_w_i => rdata,
        adr_w_i => ram_waddr,
        wre_i   => ram_write,
        clock   => clock );

    -- lookup of the registered request
    crit_beat  <= unsigned(r_adr(g_line_bits-1 downto c_beat_bits));
    cacheable  <= '1' when unsigned(r_adr(31 downto g_cacheable_bits)) = 0 and disable = '0' else '0';
    is_boot    <= '1' when g_bootrom and r_adr(31 downto 16) = g_bootaddr else '0';
    tag_lookup <= '1' & r_adr(g_cacheable_bits-1 downto g_size_bits);
    hit        <= '1' when tag_rdata = tag_lookup and cacheable = '1' else '0';

    ready  <= not (r_pend and not hit) when state = idle else '0';
    accept <= ready and cpu_req.ena_o;

    -- reply to the CPU
    r_ram32: if not g_mem_64 generate
        ram_word <= ram_rdata;
        rword    <= rdata;
    end generate;
    r_ram64: if g_mem_64 generate
        ram_word <= ram_rdata(63 downto 32) when r_adr(2) = '1' else ram_rdata(31 downto 0);
        rword    <= rdata(63 downto 32) when r_adr(2) = '1' else rdata(31 downto 0);
    end generate;

    cpu_resp.dat_i <= r_data when outsel_reg = '1' else ram_word;
    cpu_resp.ena_i <= ready;

    -- memory writes: line data during a fill, tags at the end of a fill and during the sweep
    ram_write <= '1' when state = fill and dack = '1' and r_fill = '1' else '0';
    ram_waddr <= r_adr(g_size_bits-1 downto g_line_bits) & std_logic_vector(r_dcnt);

    tag_write <= '1' when state = sweep else
                 '1' when ram_write = '1' and r_dcnt = c_last_beat else '0';
    tag_waddr <= std_logic_vector(r_sweep) when state = sweep else
                 r_adr(g_size_bits-1 downto g_line_bits);
    tag_wdata <= (others => '0') when state = sweep else tag_lookup;

    -- memory bus
    r_bus32: if not g_mem_64 generate
        process(r_req, r_adr, r_rcnt)
        begin
            mem_req             <= c_mem_req_32_init;
            mem_req.tag         <= g_tag;
            mem_req.request     <= r_req;
            mem_req.read_writen <= '1';
            mem_req.byte_en     <= "1111";
            mem_req.address     <= unsigned(r_adr(25 downto g_line_bits)) & r_rcnt & "00";
        end process;
        mem_req_64 <= c_mem_req_64_init;
        rack  <= '1' when mem_resp.rack = '1' and mem_resp.rack_tag = g_tag else '0';
        dack  <= '1' when mem_resp.dack_tag = g_tag else '0';
        rdata <= mem_resp.data;
    end generate;

    r_bus64: if g_mem_64 generate
        process(r_req, r_adr, r_rcnt)
        begin
            mem_req_64             <= c_mem_req_64_init;
            mem_req_64.tag         <= c_bus_tag_64;
            mem_req_64.request     <= r_req;
            mem_req_64.read_writen <= '1';
            mem_req_64.byte_en     <= X"FF";
            -- address counts 16-bit units; beats are aligned to 8 bytes
            mem_req_64.address     <= unsigned(r_adr(27 downto g_line_bits)) & r_rcnt & "00";
        end process;
        mem_req <= c_mem_req_32_init;
        rack  <= '1' when mem_resp_64.rack = '1' and mem_resp_64.rack_tag = c_bus_tag_64 else '0';
        dack  <= '1' when mem_resp_64.dack_tag = c_bus_tag_64 else '0';
        rdata <= mem_resp_64.data;
    end generate;

    -- boot ROM, read with the registered address in the cycle the miss is found
    bram_req.ena     <= '1' when state = idle and r_pend = '1' and is_boot = '1' else '0';
    bram_req.wen     <= '0';
    bram_req.address <= unsigned(r_adr(bram_req.address'range));
    bram_req.data    <= (others => '0');

    st_done <= sweep when flush = '1' or r_flush = '1' else idle; -- r_sweep is zero after a sweep

    process(clock)
    begin
        if rising_edge(clock) then
            case state is
            when sweep =>
                r_sweep <= r_sweep + 1;
                if signed(r_sweep) = -1 then
                    state <= idle;
                end if;

            when idle =>
                if accept = '1' then
                    r_adr      <= cpu_req.adr_o;
                    r_pend     <= '1';
                    outsel_reg <= '0';
                elsif ready = '1' then
                    r_pend     <= '0'; -- answered, output holds
                else -- miss
                    if is_boot = '1' then
                        state <= boot;
                    else
                        state  <= fill;
                        r_req  <= '1';
                        r_fill <= cacheable;
                        if cacheable = '1' then
                            r_rcnt <= (others => '0');
                            r_dcnt <= (others => '0');
                        else
                            r_rcnt <= crit_beat;
                            r_dcnt <= crit_beat;
                        end if;
                    end if;
                end if;

            when fill =>
                if rack = '1' and r_req = '1' then
                    if r_fill = '0' or r_rcnt = c_last_beat then
                        r_req <= '0';
                    end if;
                    r_rcnt <= r_rcnt + 1;
                end if;
                if dack = '1' then
                    if r_dcnt = crit_beat then
                        r_data <= rword;
                    end if;
                    if r_fill = '0' or r_dcnt = c_last_beat then
                        state      <= st_done;
                        r_pend     <= '0';
                        outsel_reg <= '1';
                    end if;
                    r_dcnt <= r_dcnt + 1;
                end if;

            when boot =>
                r_data     <= bram_resp.data;
                state      <= st_done;
                r_pend     <= '0';
                outsel_reg <= '1';

            end case;

            -- A flush starts at once, or directly after the current access to memory or the boot
            -- ROM: no request may be accepted in between, because its lookup would see old tags.
            if flush = '1' then
                if state = idle or state = sweep then
                    state   <= sweep;
                    r_sweep <= (others => '0');
                    r_req   <= '0';
                else
                    r_flush <= '1';
                end if;
            elsif state = sweep then
                r_flush <= '0';
            end if;

            if reset = '1' then
                r_flush    <= '0';
                state      <= sweep;
                r_sweep    <= (others => '0');
                r_pend     <= '0';
                r_req      <= '0';
                outsel_reg <= '0';
            end if;
        end if;
    end process;

-- synthesis translate_off
-- synopsis translate_off
    p_check: process(clock)
    begin
        if rising_edge(clock) then
            assert ram_read = '0' or (ram_write = '0' and tag_write = '0')
                report "line_icache: RAM read and write in the same cycle" severity failure;
        end if;
    end process;
-- synthesis translate_on
-- synopsis translate_on
end architecture;
