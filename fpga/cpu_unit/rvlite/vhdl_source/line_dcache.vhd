--------------------------------------------------------------------------------
-- Gideon's Logic B.V. - Copyright 2026
--
-- Description: Direct mapped, write-through data cache with multi-beat line
--              fills. It sits between the data port of the core and the data
--              side 'bus_converter'.
--
--  Lookup
--  * A request is accepted in state 'idle'. In that cycle the tag RAM and the
--    data RAM are read at its address. In the next cycle (the lookup cycle,
--    r_pend = '1') the tag is compared. A tag is the line address above the
--    cache size, with a valid bit on top; an all-zero tag is invalid.
--  * Addresses at or above 2**g_cacheable_bits, such as I/O and the boot ROM,
--    are uncacheable and pass to the bus_converter.
--  * The RAMs are read only in state 'idle', and never while a fill is
--    writing beats; they are written only when no read takes place. So
--    read-during-write behavior of the block RAMs is never relied upon.
--
--  Load hit
--  * The data RAM output is the result. It is valid in the lookup cycle,
--    and the next request can be accepted in that cycle, so hits run back to
--    back, one per cycle.
--
--  Load miss: line fill
--  * The cache enters 'fill' and holds the CPU until the whole line is in,
--    or with g_early_restart until the word it asked for arrives.
--  * In the first cycle of the fill, the new tag is written to the tag RAM
--    and to its snoop copy. The old line at that index is replaced without a
--    write-back, because lines are never dirty. When an invalidation takes
--    the tag write port in that cycle, the tag is written in the next one.
--  * The beats are read from word 0 of the line upwards, one 32-bit request
--    each on port 'mem_req', back to back. The first request is presented
--    only once the tag is written, and once the bus_converter holds no
--    posted store (both use the same memory tag); after that, each 'rack'
--    moves on to the next word.
--  * Memory returns the beats in order, and each one is written to the data
--    RAM as it arrives (r_filling = '1'). The word the CPU asked for is also
--    kept in r_data. After the last beat the cache returns to 'idle' and
--    hands r_data to the CPU.
--
--  Early restart (g_early_restart)
--  * The beats are read starting at the requested word, wrapping around
--    within the line (critical word first). The line address and that
--    word's offset are kept in r_fline and r_foff for the whole fill.
--  * On the first beat the cache returns to 'idle' and hands r_data to the
--    CPU in the next cycle, while the rest of the line keeps arriving.
--  * The CPU may then present its next request, which is accepted, because
--    handing over data also accepts the next request in this interface. It
--    is accepted without reading the RAMs (r_stale = '1') and waits (hold)
--    until the last beat is in. Then the RAMs are read again at its address
--    (reread), and its lookup follows in the next cycle. So a load or store
--    right after a miss costs no more than it would without early restart;
--    the gain is the instructions that run during the rest of the fill.
--
--  Tag written first
--  * Why the tag is written first: the line is tagged valid while its data
--    is still arriving, but the CPU cannot read it then. Meanwhile, every
--    write by another master that memory executes after the first beat finds
--    the line in the snoop copy and invalidates it, whether that write hits a
--    word that was already read or one still to come. A write that memory
--    executes before the first beat is already in the data that is read.
--
--  Stores
--  * Stores are write-through. In the lookup cycle the store is issued to the
--    bus_converter, and the cache waits in 'pass' until the bus_converter
--    reports that memory has accepted it. The RAMs are not read in the lookup
--    cycle of a store, because the data RAM may be written.
--  * With g_posted_stores, a store to a cacheable address does not wait: the
--    bus_converter holds it until memory accepts it, and the cache is ready
--    for the next request in the next cycle. Loads that hit continue
--    meanwhile. The next store or uncacheable access waits in its lookup
--    until the bus_converter is ready, which keeps all of them in program
--    order; a fill waits before its first request (see above). Stores to I/O
--    and other uncacheable addresses are never posted.
--  * Store hit: the written bytes (sel_o) are merged into the cached word,
--    which was read when the store was accepted, and the word is written
--    back to the data RAM. The tag is not touched, and lines are never dirty.
--  * Store miss: the cache is not changed (no write-allocate). Memory holds
--    the new data, so a later load of that line simply misses and fills.
--    With write-allocate, every store miss would cost a line fill, or the
--    cache would need a valid bit per byte. Store streams such as memset,
--    memcpy destinations and outgoing buffers would then also push useful
--    lines out of the cache.
--  * The CPU's own stores are not snooped. The cache stays correct because a
--    hit updates the cached word and a miss changes nothing.
--
--  Invalidation
--  * A pulse on 'inv_valid' invalidates the line holding byte address
--    'inv_addr', if that line is cached. The port is meant to be driven by
--    'mem_write_snoop', which reports every write by another master that
--    the memory controller accepts.
--  * The address is looked up in the snoop copy of the tag RAM, which gives a
--    second read port, so the CPU side is not involved. A write to a line that
--    is not cached, which is almost every write in the system, ends there and
--    costs nothing.
--  * Only when the line is cached is its tag zeroed, two cycles after the
--    pulse. If the cache is idle, the zeroing holds the CPU for that one
--    cycle, because the tag RAM is not read while it is written; in states
--    'fill' and 'pass' the CPU is waiting anyway and there is no extra stall.
--    A pulse is accepted in every cycle.
--  * Writes to any word of a line invalidate the whole line.
--------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

library work;
use work.core_pkg.all;
use work.mem_bus_pkg.all;

entity line_dcache is
generic (
    g_size_bits         : natural := 11;    -- 2**11 = 2 KB of data
    g_line_bits         : natural := 5;     -- 2**5 = 32 bytes per line
    g_cacheable_bits    : natural := 26;    -- cache addresses below 64 MB, all of the memory bus
    g_early_restart     : boolean := false; -- critical word first; the CPU continues after the first beat
    g_posted_stores     : boolean := true;  -- cacheable stores do not wait until memory accepts them
    g_tag               : std_logic_vector(7 downto 0) := X"21" );
port (
    clock       : in  std_logic;
    reset       : in  std_logic;

    cpu_req     : in  t_dmem_req;
    cpu_resp    : out t_dmem_resp;

    -- everything that is not a cached load
    bc_req      : out t_dmem_req;
    bc_resp     : in  t_dmem_resp;

    -- line fills
    mem_req     : out t_mem_req_32;
    mem_resp    : in  t_mem_resp_32;

    -- invalidation of the line that holds inv_addr
    inv_valid   : in  std_logic := '0';
    inv_addr    : in  unsigned(25 downto 0) := (others => '0') );
end entity;

architecture arch of line_dcache is
    constant c_beats_bits   : natural := g_line_bits - 2;
    constant c_index_bits   : natural := g_size_bits - g_line_bits;
    constant c_word_bits    : natural := g_size_bits - 2;
    constant c_tag_width    : natural := g_cacheable_bits - g_size_bits + 1;
    constant c_last_beat    : unsigned(c_beats_bits-1 downto 0) := (others => '1');

    type t_state is (sweep, idle, fill, pass);
    signal state        : t_state;
    type t_outsel is (ram, reg, bc);
    signal outsel       : t_outsel;

    signal r_req        : t_dmem_req;   -- last accepted request
    signal r_pend       : std_logic;    -- its lookup is due
    signal r_data       : std_logic_vector(31 downto 0);
    signal r_mreq       : std_logic;
    signal r_rcnt       : unsigned(c_beats_bits-1 downto 0);
    signal r_dcnt       : unsigned(c_beats_bits-1 downto 0);
    signal r_sweep      : unsigned(c_index_bits-1 downto 0);
    signal r_tagw       : std_logic;    -- tag of the line being filled is still to be written
    signal r_filling    : std_logic;    -- beats of a fill are still to arrive
    signal r_fline      : std_logic_vector(25 downto g_line_bits); -- line being filled
    signal r_foff       : unsigned(c_beats_bits-1 downto 0) := (others => '0'); -- its first word
    signal r_stale      : std_logic;    -- request was accepted during a fill, RAMs not read
    signal hold         : std_logic;
    signal reread       : std_logic;
    signal ram_ena      : std_logic;
    signal ram_radr     : std_logic_vector(g_size_bits-1 downto 2);
    signal f_line       : std_logic_vector(25 downto g_line_bits);
    signal bc_need      : std_logic;
    signal bc_go        : std_logic;
    signal post         : std_logic;
    signal fill_req     : std_logic;

    -- invalidation pipeline: port (lookup in snoop tag RAM), s (compare), inv (write)
    signal inv_adr      : std_logic_vector(31 downto 0);
    signal s_valid      : std_logic;
    signal s_adr        : std_logic_vector(31 downto 0);
    signal s_rdata      : std_logic_vector(c_tag_width-1 downto 0);
    signal s_lookup     : std_logic_vector(c_tag_width-1 downto 0);
    signal s_hit        : std_logic;
    signal inv_pend     : std_logic;
    signal inv_index    : std_logic_vector(c_index_bits-1 downto 0);
    signal fill_tagw    : std_logic;

    signal cacheable    : std_logic;
    signal hit          : std_logic;
    signal load_hit     : std_logic;
    signal ready        : std_logic;
    signal accept       : std_logic;
    signal ram_read     : std_logic;
    signal rack         : std_logic;
    signal dack         : std_logic;

    signal tag_rdata    : std_logic_vector(c_tag_width-1 downto 0);
    signal tag_wdata    : std_logic_vector(c_tag_width-1 downto 0);
    signal tag_waddr    : std_logic_vector(c_index_bits-1 downto 0);
    signal tag_write    : std_logic;
    signal tag_lookup   : std_logic_vector(c_tag_width-1 downto 0);

    signal ram_rdata    : std_logic_vector(31 downto 0);
    signal ram_wdata    : std_logic_vector(31 downto 0);
    signal ram_waddr    : std_logic_vector(c_word_bits-1 downto 0);
    signal ram_write    : std_logic;
    signal store_hit    : std_logic;
    signal merged       : std_logic_vector(31 downto 0);
begin
    assert c_beats_bits >= 1
        report "line_dcache: a line must hold at least two words" severity failure;

    -- No read in the lookup cycle of a store, because the RAM may be written then,
    -- nor while an invalidation is written; that cycle holds the CPU side. During
    -- a fill a request is accepted without a read; it is read again (reread) once
    -- the fill is complete, and its lookup waits until then (hold).
    hold     <= inv_pend or (r_pend and r_stale);
    reread   <= '1' when state = idle and r_pend = '1' and r_stale = '1' and r_filling = '0' and
                inv_pend = '0' else '0';
    ram_read <= cpu_req.ena_o when state = idle and hold = '0' and r_filling = '0' and
                not (r_pend = '1' and r_req.we_o = '1') else '0';
    ram_ena  <= ram_read or reread;
    ram_radr <= r_req.adr_o(g_size_bits-1 downto 2) when reread = '1' else
                cpu_req.adr_o(g_size_bits-1 downto 2);

    i_tag_ram: entity work.dsram
    generic map (
        g_width => c_tag_width,
        g_depth => c_index_bits )
    port map (
        dat_o   => tag_rdata,
        adr_i   => ram_radr(g_size_bits-1 downto g_line_bits),
        ena_i   => ram_ena,
        dat_w_i => tag_wdata,
        adr_w_i => tag_waddr,
        wre_i   => tag_write,
        clock   => clock );

    i_data_ram: entity work.dsram
    generic map (
        g_width => 32,
        g_depth => c_word_bits )
    port map (
        dat_o   => ram_rdata,
        adr_i   => ram_radr,
        ena_i   => ram_ena,
        dat_w_i => ram_wdata,
        adr_w_i => ram_waddr,
        wre_i   => ram_write,
        clock   => clock );

    -- Copy of the tag RAM, read by the invalidation port. It is written together
    -- with the tag RAM. A read that coincides with a write to the same index
    -- returns an undefined tag, which is harmless: the entry is being invalidated,
    -- or it receives the tag of a fill whose reads memory has not accepted yet.
    i_snoop_tag_ram: entity work.dsram
    generic map (
        g_width => c_tag_width,
        g_depth => c_index_bits )
    port map (
        dat_o   => s_rdata,
        adr_i   => inv_adr(g_size_bits-1 downto g_line_bits),
        ena_i   => inv_valid,
        dat_w_i => tag_wdata,
        adr_w_i => tag_waddr,
        wre_i   => tag_write,
        clock   => clock );

    inv_adr  <= std_logic_vector(resize(inv_addr, 32));
    s_lookup <= '1' & s_adr(g_cacheable_bits-1 downto g_size_bits);
    s_hit    <= '1' when s_valid = '1' and s_rdata = s_lookup and
                unsigned(s_adr(31 downto g_cacheable_bits)) = 0 else '0';

    process(clock)
    begin
        if rising_edge(clock) then
            s_valid   <= inv_valid;
            s_adr     <= inv_adr;
            inv_pend  <= s_hit;
            inv_index <= s_adr(g_size_bits-1 downto g_line_bits);
            if reset = '1' then
                s_valid  <= '0';
                inv_pend <= '0';
            end if;
        end if;
    end process;

    -- lookup of the registered request
    cacheable  <= '1' when unsigned(r_req.adr_o(31 downto g_cacheable_bits)) = 0 else '0';
    tag_lookup <= '1' & r_req.adr_o(g_cacheable_bits-1 downto g_size_bits);
    hit        <= '1' when tag_rdata = tag_lookup and cacheable = '1' else '0';
    load_hit   <= hit and not r_req.we_o;
    store_hit  <= '1' when state = idle and hold = '0' and r_pend = '1' and r_req.we_o = '1' and hit = '1' and
                  bc_resp.ena_i = '1' else '0';

    ready  <= not (r_pend and not load_hit) and not hold when state = idle else '0';
    accept <= ready and cpu_req.ena_o;

    with outsel select cpu_resp.dat_i <=
        ram_rdata       when ram,
        r_data          when reg,
        bc_resp.dat_i   when others;
    cpu_resp.ena_i <= ready;

    -- store hit: merge the written bytes into the cached word, read in the lookup
    g_merge: for i in 0 to 3 generate
        merged(8*i+7 downto 8*i) <= r_req.dat_o(8*i+7 downto 8*i) when r_req.sel_o(i) = '1' else
                                    ram_rdata(8*i+7 downto 8*i);
    end generate;

    -- Beats are written as they arrive. A store hit cannot coincide with a fill,
    -- because a request accepted during a fill holds until the fill is complete.
    ram_write <= '1' when r_filling = '1' and dack = '1' else store_hit;
    ram_wdata <= mem_resp.data when r_filling = '1' else merged;
    -- Without early restart r_req is stable during the whole fill, and the fill
    -- starts at word 0 (r_foff stays zero).
    f_line    <= r_fline when g_early_restart else r_req.adr_o(25 downto g_line_bits);
    ram_waddr <= f_line(g_size_bits-1 downto g_line_bits) & std_logic_vector(r_dcnt + r_foff) when r_filling = '1' else
                 r_req.adr_o(g_size_bits-1 downto 2);

    -- The tag of a fill is written in its first cycle, or later when an
    -- invalidation takes that cycle; the reads wait for it. The CPU cannot see
    -- the line before the fill is complete: it only gets the first word, from
    -- r_data. A sweep drops invalidations.
    fill_tagw <= '1' when state = fill and r_tagw = '1' and inv_pend = '0' else '0';

    tag_write <= '1' when state = sweep else inv_pend or fill_tagw;
    tag_waddr <= std_logic_vector(r_sweep) when state = sweep else
                 inv_index when inv_pend = '1' else
                 r_req.adr_o(g_size_bits-1 downto g_line_bits);
    tag_wdata <= (others => '0') when state = sweep or inv_pend = '1' else tag_lookup;

    -- Pass-through: issued in the lookup cycle once the bus_converter is ready,
    -- which is when it has no posted store left. A posted store (a cacheable
    -- store with g_posted_stores) completes in that cycle; anything else waits
    -- in 'pass' for the bus_converter.
    bc_need <= '1' when state = idle and hold = '0' and r_pend = '1' and load_hit = '0' and
               (r_req.we_o = '1' or cacheable = '0') else '0';
    bc_go   <= bc_need and bc_resp.ena_i;
    post    <= '1' when g_posted_stores and r_req.we_o = '1' and cacheable = '1' else '0';

    process(r_req, bc_go)
    begin
        bc_req <= r_req;
        bc_req.ena_o <= bc_go;
    end process;

    -- line fills; with early restart, critical word first, wrapping around within the line
    -- A fill and a store in the bus_converter share the memory tag, so the fill
    -- requests nothing until a posted store has been accepted by memory; then
    -- every 'rack' with that tag is for the fill.
    fill_req <= r_mreq and not (r_tagw and inv_pend) and bc_resp.ena_i;

    process(fill_req, f_line, r_foff, r_rcnt)
    begin
        mem_req             <= c_mem_req_32_init;
        mem_req.tag         <= g_tag;
        mem_req.request     <= fill_req;
        mem_req.read_writen <= '1';
        mem_req.byte_en     <= "1111";
        mem_req.address     <= unsigned(f_line) & (r_rcnt + r_foff) & "00";
    end process;
    rack <= '1' when mem_resp.rack = '1' and mem_resp.rack_tag = g_tag else '0';
    dack <= '1' when mem_resp.dack_tag = g_tag else '0';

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
                if hold = '1' then
                    if reread = '1' then
                        r_stale <= '0'; -- the lookup follows in the next cycle
                    end if;
                elsif accept = '1' then
                    r_req   <= cpu_req;
                    r_pend  <= '1';
                    if g_early_restart then
                        r_stale <= r_filling;
                    end if;
                    outsel  <= ram;
                elsif ready = '1' then
                    r_pend <= '0'; -- answered, output holds
                elsif r_req.we_o = '0' and cacheable = '1' then -- load miss
                    state     <= fill;
                    r_mreq    <= '1';
                    r_rcnt    <= (others => '0');
                    r_dcnt    <= (others => '0');
                    r_tagw    <= '1';
                    r_filling <= '1';
                    if g_early_restart then
                        r_fline <= r_req.adr_o(25 downto g_line_bits);
                        r_foff  <= unsigned(r_req.adr_o(g_line_bits-1 downto 2));
                    end if;
                elsif bc_go = '1' then -- store, or uncacheable access
                    if post = '1' then
                        r_pend <= '0'; -- the bus_converter holds the store
                    else
                        state <= pass;
                    end if;
                end if; -- otherwise wait for a posted store to be accepted

            when fill => -- until the first beat (early restart) or the last one
                if fill_tagw = '1' then
                    r_tagw <= '0';
                end if;
                if dack = '1' and (g_early_restart or r_dcnt = c_last_beat) then
                    state  <= idle;
                    r_pend <= '0';
                    outsel <= reg;
                end if;

            when pass =>
                if bc_resp.ena_i = '1' then
                    state  <= idle;
                    r_pend <= '0';
                    outsel <= bc;
                end if;

            end case;

            -- the rest of the line arrives while the CPU continues
            if rack = '1' and fill_req = '1' then
                if r_rcnt = c_last_beat then
                    r_mreq <= '0';
                end if;
                r_rcnt <= r_rcnt + 1;
            end if;
            if dack = '1' and r_filling = '1' then
                if (g_early_restart and r_dcnt = 0) or
                   (not g_early_restart and r_dcnt = unsigned(r_req.adr_o(g_line_bits-1 downto 2))) then
                    r_data <= mem_resp.data;
                end if;
                if r_dcnt = c_last_beat then
                    r_filling <= '0';
                end if;
                r_dcnt <= r_dcnt + 1;
            end if;

            if reset = '1' then
                state  <= sweep;
                r_sweep <= (others => '0');
                r_pend <= '0';
                r_mreq <= '0';
                r_tagw <= '0';
                r_filling <= '0';
                r_stale <= '0';
                outsel <= ram;
            end if;
        end if;
    end process;

-- synthesis translate_off
-- synopsis translate_off
    p_check: process(clock)
    begin
        if rising_edge(clock) then
            assert ram_ena = '0' or (ram_write = '0' and tag_write = '0')
                report "line_dcache: RAM read and write in the same cycle" severity failure;
        end if;
    end process;
-- synthesis translate_on
-- synopsis translate_on
end architecture;
