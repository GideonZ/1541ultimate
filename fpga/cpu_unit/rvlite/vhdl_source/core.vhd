--------------------------------------------------------------------------------
-- Gideon's Logic B.V. - Copyright 2023
--
-- Description: Top level of the Risc-V CPU core, dubbed "Frenix".
--              The CPU has two buses; the instruction bus and data bus. Both
--              buses assume a one-cycle latency from the request to the
--              response. When wait cycles are necessary, the 'ena_i' signal
--              can be de-asserted in the response. The interrupt input is
--              level triggered, and masked through the CSR. It causes the
--              external machine interupt (MIE), cause 0x8000000B.
--------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use work.core_pkg.all;

entity core is
generic (
    g_gprf_ram  : string := "auto";
    g_hart_id   : natural := 0;
    g_mult      : boolean := true;
    g_forwarding: boolean := false;
    g_trng      : boolean := false; -- 'seed' CSR (Zkr)
    g_trng_raw  : boolean := false; -- raw samples of the TRNG in CSR 0x7C0, for tests only
    g_debug     : boolean := false; -- debug mode, triggers and FENCE.I; see core_debug
    g_triggers  : positive := 2;    -- number of hardware breakpoints / watchpoints
    g_start_addr: std_logic_vector(31 downto 0) := X"00000000";
    g_version   : std_logic_vector(31 downto 0) := X"475A0001"
);
port (
    clock       : in  std_logic;
    reset       : in  std_logic;
    irq         : in  std_logic;
    dbg_i       : in  t_debug_req := c_debug_req_init;
    dbg_o       : out t_debug_resp;
    fence_i     : out std_logic; -- pulse: clear the instruction cache
    imem_req    : out t_imem_req;
    imem_resp   : in  t_imem_resp;
    dmem_req    : out t_dmem_req;
    dmem_resp   : in  t_dmem_resp
);
end entity;

architecture structural of core is
    signal dec_ready    : std_logic;
    signal ex_ready     : std_logic;
    signal wb_ready     : std_logic;

    signal fetch_i      : t_fetch_in;
    signal fetch_o      : t_fetch_out;
    signal decode_o     : t_decode_out;
    signal exec_o       : t_execute_out;
    signal wb           : t_writeback;
    signal gprf_req     : t_gprf_req;
    signal gprf_resp    : t_gprf_resp;
    signal csr_req      : t_csr_req;
    signal csr_resp     : t_csr_resp;

    signal hazard_rs1ex : std_logic;
    signal hazard_rs2ex : std_logic;
    signal hazard_rs1wb : std_logic;
    signal hazard_rs2wb : std_logic;
    signal hazard       : std_logic;
    signal hazard_data  : std_logic;
    signal reg_rd_d     : std_logic_vector(4 downto 0);
    signal reg_write_d  : std_logic;
    signal gprf_exec    : t_gprf_resp;
    signal wb_fwd       : std_logic_vector(31 downto 0);

    signal dec_i        : t_fetch_out;
    signal dec_busy     : std_logic;
    signal dec_irq      : std_logic;
    signal fetch_ready  : std_logic;
    signal dmem_req_i   : t_dmem_req;
    signal csr_req_i    : t_csr_req;
    signal csr_resp_i   : t_csr_resp;
    signal dbg_mode     : std_logic;
    signal dbg_no_irq   : std_logic;
    signal dbg_no_trap  : std_logic;
    signal dbg_no_jump  : std_logic;
    signal dbg_take     : std_logic;
    signal dbg_hold     : std_logic;
    signal dbg_dpc      : std_logic_vector(31 downto 0);
    signal dbg_rdata    : std_logic_vector(31 downto 0);
    signal dbg_wdata    : std_logic_vector(31 downto 0);
begin
    fetch_i.branch <= exec_o.do_jump;
    fetch_i.branch_target <= exec_o.target_pc;

    -- Hazards exists when read from register file is from data that still needs to be written to regfile.
    -- In case of this pipeline, the invalid register data coincides with 'decode_o', or 'exec_i'.
    -- 'decode_o' says: "I have read the register", and the hazard detection says: "fine, but it was invalid,
    -- read it again!"
    -- This means that the decoded instruction becomes invalid and exec should not execute it.
    r_stall: if not g_forwarding generate
        reg_rd_d     <= exec_o.reg_rd when rising_edge(clock);
        reg_write_d  <= exec_o.reg_write when rising_edge(clock);
        hazard_rs1ex <= decode_o.reg_rs1_read when (exec_o.reg_rd = decode_o.reg_rs1 and exec_o.reg_write = '1') else '0';
        hazard_rs2ex <= decode_o.reg_rs2_read when (exec_o.reg_rd = decode_o.reg_rs2 and exec_o.reg_write = '1') else '0';
        hazard_rs1wb <= decode_o.reg_rs1_read when (reg_rd_d = decode_o.reg_rs1 and reg_write_d = '1') else '0';
        hazard_rs2wb <= decode_o.reg_rs2_read when (reg_rd_d = decode_o.reg_rs2 and reg_write_d = '1') else '0';
        gprf_exec    <= gprf_resp;
    end generate;

    -- With forwarding, execute takes a register value from the instruction in writeback,
    -- or from the last value written to the register file. The latter covers a register
    -- file read at the same clock edge as the write. Only the result of a load that is
    -- still in writeback cannot be forwarded; that causes a hazard (load-use stall).
    r_forward: if g_forwarding generate
        signal wb_data_d    : std_logic_vector(31 downto 0);
        signal load_in_wb   : std_logic;
    begin
        process(clock)
        begin
            if rising_edge(clock) then
                if ex_ready = '1' then -- writeback completes, register file is written
                    reg_rd_d    <= exec_o.reg_rd;
                    reg_write_d <= exec_o.reg_write;
                    wb_data_d   <= wb.data;
                end if;
                if reset = '1' then
                    reg_write_d <= '0';
                end if;
            end if;
        end process;

        load_in_wb   <= '1' when exec_o.reg_write = '1' and exec_o.reg_write_sel = WB_MEM else '0';
        hazard_rs1ex <= decode_o.reg_rs1_read when (exec_o.reg_rd = decode_o.reg_rs1 and load_in_wb = '1') else '0';
        hazard_rs2ex <= decode_o.reg_rs2_read when (exec_o.reg_rd = decode_o.reg_rs2 and load_in_wb = '1') else '0';
        hazard_rs1wb <= '0';
        hazard_rs2wb <= '0';

        gprf_exec.dat_a_o <= wb_fwd    when exec_o.reg_write = '1' and exec_o.reg_rd = decode_o.reg_rs1 else
                             wb_data_d when reg_write_d = '1' and reg_rd_d = decode_o.reg_rs1 else
                             gprf_resp.dat_a_o;
        gprf_exec.dat_b_o <= wb_fwd    when exec_o.reg_write = '1' and exec_o.reg_rd = decode_o.reg_rs2 else
                             wb_data_d when reg_write_d = '1' and reg_rd_d = decode_o.reg_rs2 else
                             gprf_resp.dat_b_o;
    end generate;

    hazard_data  <= hazard_rs1ex or hazard_rs2ex or hazard_rs1wb or hazard_rs2wb;
    hazard       <= hazard_data or dbg_hold;

    r_debug: if g_debug generate
        i_debug: entity work.core_debug
        generic map (
            g_triggers  => g_triggers
        )
        port map (
            clock       => clock,
            reset       => reset,
            dbg_i       => dbg_i,
            dbg_o       => dbg_o,
            fetch_i     => fetch_o,
            dec_ready   => dec_ready,
            dec_busy    => dec_busy,
            hazard      => hazard_data,
            flush       => exec_o.do_jump,
            exec_i      => decode_o,
            mem_address => dmem_req_i.adr_o,
            exec_ready  => wb_ready,
            wb_busy     => exec_o.valid,
            debug_mode  => dbg_mode,
            no_irq      => dbg_no_irq,
            no_trap     => dbg_no_trap,
            no_jump     => dbg_no_jump,
            take_o      => dbg_take,
            hold_o      => dbg_hold,
            dpc_o       => dbg_dpc,
            csr_i       => csr_req,
            csr_wdata   => dbg_wdata,
            csr_rdata   => dbg_rdata
        );

        -- In debug mode, the fetch unit stands still, and instructions come from the debug module.
        fetch_ready <= dec_ready and not dbg_mode;
        dec_irq     <= csr_resp.irq and not dbg_no_irq;

        process(fetch_o, dbg_i, dbg_mode)
        begin
            dec_i <= fetch_o;
            if dbg_mode = '1' then
                dec_i.instruction <= dbg_i.instruction;
                dec_i.inst_valid  <= dbg_i.inst_valid;
            end if;
        end process;

        process(csr_req, dbg_no_trap)
        begin
            csr_req_i <= csr_req;
            if dbg_no_trap = '1' then
                csr_req_i.trap.trap <= '0';
                csr_req_i.trap.mret <= '0';
            end if;
        end process;

        process(csr_resp, dbg_mode, dbg_dpc)
        begin
            csr_resp_i <= csr_resp;
            if dbg_mode = '1' then
                csr_resp_i.mepc <= dbg_dpc; -- MRET leaves debug mode
            end if;
        end process;
    end generate;

    r_no_debug: if not g_debug generate
        fetch_ready <= dec_ready;
        dec_irq     <= csr_resp.irq;
        dec_i       <= fetch_o;
        csr_req_i   <= csr_req;
        csr_resp_i  <= csr_resp;
        dbg_no_jump <= '0';
        dbg_take    <= '0';
        dbg_hold    <= '0';
        dbg_rdata   <= (others => '0');
        dbg_o       <= (data => (others => '0'), others => '0');
    end generate;

    i_fetch: entity work.fetch
    generic map (
        g_start_addr => g_start_addr
    )
    port map (
        clock   => clock,
        reset   => reset,
        fetch_i => fetch_i,
        fetch_o => fetch_o,
        imem_o  => imem_req,
        imem_i  => imem_resp,
        rdy_i   => fetch_ready
    );

    i_decode: entity work.decode
    generic map (
        g_mult   => g_mult,
        g_trng   => g_trng,
        g_fence_i => g_debug
    )
    port map (
        clock    => clock,
        reset    => reset,
        decode_i => dec_i,
        decode_o => decode_o,
        gprf_o   => gprf_req,
        irq_i    => dec_irq,
        flush    => exec_o.do_jump,
        hazard   => hazard,
        rdy_i    => ex_ready,
        rdy_o    => dec_ready,
        busy     => dec_busy
    );

    i_gprf: entity work.gprf
    generic map (
        g_ram_style => g_gprf_ram
    )
    port map (
        clock  => clock,
        gprf_i => gprf_req,
        gprf_o => gprf_resp,
        wb_i   => wb
    );

    i_exec: entity work.execute
    generic map (
        g_mult   => g_mult
    )
    port map (
        clock     => clock,
        reset     => reset,
        exec_i    => decode_o,
        exec_o    => exec_o,
        gprf_i    => gprf_exec,
        csr_resp  => csr_resp_i,
        csr_req   => csr_req,
        dbg_take  => dbg_take,
        dbg_no_jump => dbg_no_jump,
        fence_i   => fence_i,
        dmem_o    => dmem_req_i,
        flush     => exec_o.do_jump,
        rdy_i     => wb_ready,
        rdy_o     => ex_ready
      );
    dmem_req <= dmem_req_i;


    i_csr: entity work.csr
    generic map (
        g_hart_id => g_hart_id,
        g_trng    => g_trng,
        g_trng_raw => g_trng_raw,
        g_version => g_version
    )
    port map (
        clock => clock,
        reset => reset,
        ena_i => wb_ready,
        int_i => irq,
        csr_i => csr_req_i,
        csr_o => csr_resp,
        dbg_rdata_i => dbg_rdata,
        dbg_wdata_o => dbg_wdata
    );

    i_wb: entity work.writeback
    port map (
        exec_i => exec_o,
        rdy_o  => wb_ready,
        fwd_o  => wb_fwd,
        dmem_i => dmem_resp,
        wb_o   => wb
    );
    
end architecture;
