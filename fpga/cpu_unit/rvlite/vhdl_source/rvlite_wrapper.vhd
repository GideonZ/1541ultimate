--------------------------------------------------------------------------------
-- Gideon's Logic B.V. - Copyright 2023
--
-- Description: This wrapper module combines the processor core with instruction
--              cache, bus converters to the bus definition used in the Ultimate,
--              and adds an optional boot rom at address 0.
--------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

library work;
    use work.mem_bus_pkg.all;
    use work.io_bus_pkg.all;
    use work.core_pkg.all;    

entity rvlite_wrapper is
generic (
    g_mult          : boolean := true;
    g_forwarding    : boolean := false; -- operand forwarding in the core
    g_trng          : boolean := false; -- true random number generator; 'seed' CSR (Zkr)
    g_trng_raw      : boolean := false; -- raw samples of the TRNG in CSR 0x7C0, for tests only
    g_gprf_ram      : string := "auto";
    g_start_addr    : std_logic_vector(31 downto 0) := X"80000000";
    g_bootrom       : boolean := true;
    g_icache        : boolean := true;
    g_line_icache   : boolean := false; -- use line_icache instead of icache (g_icache is then ignored)
    g_icache_size   : natural := 11;    -- line_icache: 2**n bytes
    g_icache_line   : natural := 5;     -- line_icache: 2**n bytes per line
    g_dcache        : boolean := false; -- line_dcache between core and data bus_converter
    g_dcache_size   : natural := 11;    -- line_dcache: 2**n bytes
    g_dcache_line   : natural := 5;     -- line_dcache: 2**n bytes per line
    g_dcache_early  : boolean := false; -- line_dcache: critical word first and early restart
    g_dcache_posted : boolean := true;  -- line_dcache: stores to memory do not wait for the memory
    g_field_engine  : boolean := false; -- field_engine on the data port at 0x2xxxxxxx
    g_fe_word       : positive := 32;   -- field_engine: word width, 16 or 32
    g_fe_stride_bits: natural := 4;     -- field_engine: 2**n words per register
    g_debug         : boolean := false; -- debug module on the dmi port, connect it to jtag_dtm
    g_triggers      : positive := 2;    -- debug: number of hardware breakpoints / watchpoints
    g_tag_i         : std_logic_vector(7 downto 0) := X"20";
    g_tag_d         : std_logic_vector(7 downto 0) := X"21" );
port (
    clock           : in    std_logic;
    reset           : in    std_logic;
    
    irq_i           : in    std_logic := '0';
    
    io_req          : out   t_io_req;
    io_resp         : in    t_io_resp;
    io_busy         : out   std_logic;
    
    mem_req         : out   t_mem_req_32;
    mem_resp        : in    t_mem_resp_32;

    -- memory controller request port, after arbitration: writes by other masters
    -- invalidate the D-cache (needed when DMA writes cacheable memory)
    snoop_req       : in    t_mem_req_32  := c_mem_req_32_init;
    snoop_resp      : in    t_mem_resp_32 := c_mem_resp_32_init;

    -- debug module interface. The debug module survives 'reset', and it can reset the CPU.
    dmi_req         : in    t_dmi_req := c_dmi_req_init;
    dmi_resp        : out   t_dmi_resp );

end entity;

architecture arch of rvlite_wrapper is

    signal cdmem_o     : t_dmem_req;
    signal cdmem_i     : t_dmem_resp;
    signal mdmem_o     : t_dmem_req;
    signal mdmem_i     : t_dmem_resp;
    signal fe_req      : t_dmem_req;
    signal fe_resp     : t_dmem_resp;
    signal fe_sel      : std_logic;
    signal fe_last     : std_logic;
    signal dmem_o      : t_dmem_req;
    signal dmem_i      : t_dmem_resp;
    signal imem_o      : t_dmem_req;
    signal imem_i      : t_dmem_resp;
    signal cimem_o     : t_imem_req;
    signal cimem_i     : t_imem_resp;

    signal dmem_req    : t_mem_req_32;
    signal dmem_resp   : t_mem_resp_32;
    signal dfill_req   : t_mem_req_32;
    signal dfill_resp  : t_mem_resp_32;
    signal inv_valid   : std_logic;
    signal inv_addr    : unsigned(25 downto 0);
    signal imem_req    : t_mem_req_32;
    signal imem_resp   : t_mem_resp_32;

    signal ibram_req   : t_bram_req;
    signal ibram_resp  : t_bram_resp;
    signal dbram_req   : t_bram_req;
    signal dbram_resp  : t_bram_resp;

    signal cpu_reset   : std_logic; -- 'reset', or reset by the debug module
    signal ndm_reset   : std_logic;
    signal dbg_req     : t_debug_req;
    signal dbg_resp    : t_debug_resp;
    signal fence_i     : std_logic;
begin
    assert g_line_icache or not (g_debug and g_icache)
        report "rvlite_wrapper: g_debug needs the line_icache, because icache cannot be flushed" severity failure;

    cpu_reset <= reset or ndm_reset;

    r_debug: if g_debug generate
        i_dm: entity work.debug_module
        port map (
            clock      => clock,
            dmi_req    => dmi_req,
            dmi_resp   => dmi_resp,
            hart_reset => cpu_reset,
            ndmreset   => ndm_reset,
            dbg_req    => dbg_req,
            dbg_resp   => dbg_resp );
    end generate;

    r_no_debug: if not g_debug generate
        ndm_reset <= '0';
        dbg_req   <= c_debug_req_init;
        dmi_resp  <= (ack => '0', data => (others => '0'));
    end generate;

    i_core: entity work.core
    generic map (
        g_mult       => g_mult,
        g_forwarding => g_forwarding,
        g_trng       => g_trng,
        g_trng_raw   => g_trng_raw,
        g_gprf_ram   => g_gprf_ram,
        g_debug      => g_debug,
        g_triggers   => g_triggers,
        g_start_addr => g_start_addr )
    port map (
        clock     => clock,
        reset     => cpu_reset,
        irq       => irq_i,
        dbg_i     => dbg_req,
        dbg_o     => dbg_resp,
        fence_i   => fence_i,
        imem_req  => cimem_o,
        imem_resp => cimem_i,
        dmem_req  => cdmem_o,
        dmem_resp => cdmem_i
    );

    r_fe: if g_field_engine generate
        -- Both slaves are ready unless busy with a request of their own, so the
        -- core may only proceed when both are; data comes from the one last accepted.
        -- A slave may only see the request when the other one is ready too. Otherwise
        -- it accepts a request that the core repeats, and the access is done again.
        fe_sel <= '1' when cdmem_o.adr_o(31 downto 28) = X"2" else '0';

        process(cdmem_o, fe_sel, fe_resp, mdmem_i)
        begin
            fe_req  <= cdmem_o;
            mdmem_o <= cdmem_o;
            fe_req.ena_o  <= cdmem_o.ena_o and fe_sel and mdmem_i.ena_i;
            mdmem_o.ena_o <= cdmem_o.ena_o and not fe_sel and fe_resp.ena_i;
        end process;

        cdmem_i.ena_i <= fe_resp.ena_i and mdmem_i.ena_i;
        cdmem_i.dat_i <= fe_resp.dat_i when fe_last = '1' else mdmem_i.dat_i;

        process(clock)
        begin
            if rising_edge(clock) then
                if cdmem_o.ena_o = '1' and fe_resp.ena_i = '1' and mdmem_i.ena_i = '1' then
                    fe_last <= fe_sel;
                end if;
                if cpu_reset = '1' then
                    fe_last <= '0';
                end if;
            end if;
        end process;

        i_fe: entity work.field_engine
        generic map (
            g_word        => g_fe_word,
            g_stride_bits => g_fe_stride_bits )
        port map (
            clock         => clock,
            reset         => cpu_reset,
            req           => fe_req,
            resp          => fe_resp );
    end generate;

    r_no_fe: if not g_field_engine generate
        mdmem_o <= cdmem_o;
        cdmem_i <= mdmem_i;
    end generate;

    r_dcache: if g_dcache generate
        i_dcache: entity work.line_dcache
        generic map (
            g_size_bits  => g_dcache_size,
            g_line_bits  => g_dcache_line,
            g_early_restart => g_dcache_early,
            g_posted_stores => g_dcache_posted,
            g_tag        => g_tag_d )
        port map (
            clock        => clock,
            reset        => cpu_reset,
            cpu_req      => mdmem_o,
            cpu_resp     => mdmem_i,
            bc_req       => dmem_o,
            bc_resp      => dmem_i,
            mem_req      => dfill_req,
            mem_resp     => dfill_resp,
            inv_valid    => inv_valid,
            inv_addr     => inv_addr );

        i_snoop: entity work.mem_write_snoop
        generic map (
            g_own_tag    => g_tag_d )
        port map (
            clock        => clock,
            reset        => cpu_reset,
            req          => snoop_req,
            resp         => snoop_resp,
            inv_valid    => inv_valid,
            inv_addr     => inv_addr );
    end generate;

    r_no_dcache: if not g_dcache generate
        dmem_o    <= mdmem_o;
        mdmem_i   <= dmem_i;
        dfill_req <= c_mem_req_32_init;
    end generate;

    r_line_icache: if g_line_icache generate
        i_cache: entity work.line_icache
        generic map (
            g_size_bits  => g_icache_size,
            g_line_bits  => g_icache_line,
            g_tag        => g_tag_i,
            g_bootrom    => g_bootrom,
            g_bootaddr   => g_start_addr(31 downto 16) )
        port map (
            clock        => clock,
            reset        => cpu_reset,
            flush        => fence_i,
            cpu_req      => cimem_o,
            cpu_resp     => cimem_i,
            mem_req      => imem_req,
            mem_resp     => imem_resp,
            mem_req_64   => open,
            bram_req     => ibram_req,
            bram_resp    => ibram_resp );
    end generate;

    r_icache: if g_icache and not g_line_icache generate
        i_cache: entity work.icache
        port map (
            clock  => clock,
            reset  => cpu_reset,
    
            disable => '0',
            
            dmem_i  => cimem_o,
            dmem_o  => cimem_i,
    
            mem_o  => imem_o,
            mem_i  => imem_i );
        end generate;
      
    r_no_icache: if not g_icache and not g_line_icache generate
        imem_o.adr_o <= cimem_o.adr_o;
        imem_o.ena_o <= cimem_o.ena_o;
        imem_o.sel_o <= X"F";
        imem_o.we_o  <= '0';
        imem_o.dat_o <= (others => '0');
        
        cimem_i.dat_i <= imem_i.dat_i;
        cimem_i.ena_i <= imem_i.ena_i;
    end generate;

    r_imem: if not g_line_icache generate
        i_imem: entity work.bus_converter
        generic map (
            g_tag        => g_tag_i,
            g_bootrom    => g_bootrom,
            g_bootaddr   => g_start_addr(31 downto 16),
            g_support_io => false )
        port map (
            clock        => clock,
            reset        => cpu_reset,
            dmem_req     => imem_o,
            dmem_resp    => imem_i,
            mem_req      => imem_req,
            mem_resp     => imem_resp,
            bram_req     => ibram_req,
            bram_resp    => ibram_resp,
            io_req       => open,
            io_resp      => c_io_resp_init );
    end generate;

    i_dmem: entity work.bus_converter
    generic map (
        g_tag        => g_tag_d,
        g_io_bit     => 28,
        g_bootrom    => g_bootrom,
        g_bootaddr   => g_start_addr(31 downto 16), 
        g_support_io => true )
    port map (
        clock        => clock,
        reset        => cpu_reset,
        dmem_req     => dmem_o,
        dmem_resp    => dmem_i,
        mem_req      => dmem_req,
        mem_resp     => dmem_resp,
        bram_req     => dbram_req,
        bram_resp    => dbram_resp,
        io_busy      => io_busy,
        io_req       => io_req,
        io_resp      => io_resp );

    i_arb: entity work.mem_bus_arbiter_pri_32
    generic map (
        g_registered => false,
        g_ports      => 3 )
    port map (
        clock        => clock,
        reset        => cpu_reset,
        reqs(0)      => dmem_req,
        reqs(1)      => dfill_req,
        reqs(2)      => imem_req,
        resps(0)     => dmem_resp,
        resps(1)     => dfill_resp,
        resps(2)     => imem_resp,
        req          => mem_req,
        resp         => mem_resp );
    
    r_boot: if g_bootrom generate
        i_bootrom: entity work.bootrom
        port map (
            clock    => clock,
            reset    => cpu_reset,
            ireq     => ibram_req,
            iresp    => ibram_resp,
            dreq     => dbram_req,
            dresp    => dbram_resp
        );        
    end generate;

end architecture;
