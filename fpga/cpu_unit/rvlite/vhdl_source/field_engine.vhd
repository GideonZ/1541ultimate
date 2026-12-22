--------------------------------------------------------------------------------
-- Entity: field_engine
-- Description: Modular arithmetic engine for elliptic curve field operations,
--              attached to the rvlite data port as a memory mapped slave.
--
--              Operand memory: 62 registers of s words of g_word bits; register
--              62 is scratch for the engine and register 63 holds the modulus. Commands, one 32-bit store each:
--                bits  2..0  op: 0 MUL (Montgomery, CIOS), 1 ADD, 2 SUB (mod p),
--                                3 CPY, 4 ZERO test
--                bits 13..8  d, bits 21..16 a, bits 29..24 b   (d = a op b)
--              All operations take a fixed number of cycles, whatever the data.
--
--              Address map (byte offsets):
--                0x0000  operand memory, word j of register r at (r * 2**g_stride_bits + j) * 4
--                0x2000  modulus, word j at j * 4 (write only)
--                0x4000  write: command into the FIFO; read: status
--                        (bit 0 zero flag, bits 15..8 g_word, bits 23..16 g_stride_bits)
--                0x4004  m' = -modulus^-1 mod 2**g_word
--                0x4008  s, the number of words per operand
--              A command store waits only while the FIFO is full; every other
--              access waits until all queued commands have completed.
--
--              Both RAMs are read and written in the same cycle only at
--              different addresses, so read-during-write behaviour never matters.
--------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

library work;
    use work.core_pkg.all;

entity field_engine is
    generic (
        g_word          : positive := 32;
        g_stride_bits   : natural  := 4;
        g_fifo_bits     : natural  := 2 );
    port (
        clock       : in  std_logic;
        reset       : in  std_logic;
        req         : in  t_dmem_req;
        resp        : out t_dmem_resp );
end entity;

architecture arch of field_engine is
    constant W      : natural := g_word;
    constant SB     : natural := g_stride_bits;
    constant c_oab  : natural := 6 + SB;    -- operand RAM address bits
    constant c_tab  : natural := SB + 1;    -- t RAM address bits: t / scratch, modulus copy

    constant c_op_mul : std_logic_vector(2 downto 0) := "000";
    constant c_op_add : std_logic_vector(2 downto 0) := "001";
    constant c_op_sub : std_logic_vector(2 downto 0) := "010";
    constant c_op_cpy : std_logic_vector(2 downto 0) := "011";
    constant c_op_zt  : std_logic_vector(2 downto 0) := "100";

    subtype t_word  is unsigned(W-1 downto 0);
    subtype t_reg   is unsigned(5 downto 0);
    subtype t_index is unsigned(SB-1 downto 0);
    constant c_preg : t_reg := "111111";   -- modulus
    constant c_sreg : t_reg := "111110";   -- scratch: t[0] for the m step

    type t_phase is (none, p_b, p_l1, p_t1, p_m, p_l2, p_t2, p_f1, p_f2, p_aa, p_ab, p_a2, p_cpy, p_zt);
    type t_step is record
        phase   : t_phase;
        j       : t_index;
        first   : std_logic;
        sub     : std_logic;
        d       : t_reg;
    end record;
    constant c_step_none : t_step := (phase => none, j => (others => '0'), first => '0', sub => '0', d => (others => '0'));

    -- command FIFO
    type t_cmd_array is array(0 to 2**g_fifo_bits - 1) of std_logic_vector(20 downto 0);
    signal fifo         : t_cmd_array;
    signal wr_ptr       : unsigned(g_fifo_bits - 1 downto 0);
    signal rd_ptr       : unsigned(g_fifo_bits - 1 downto 0);
    signal count        : unsigned(g_fifo_bits downto 0);
    signal fifo_full    : std_logic;
    signal pop          : std_logic;
    signal push_data    : std_logic_vector(20 downto 0);

    -- sequencer
    signal phase        : t_phase;
    signal i, j         : t_index;
    signal first        : std_logic;
    signal c_d, c_a, c_b: t_reg;
    signal c_sub        : std_logic;
    signal smax         : t_index;
    signal mp           : t_word;
    signal s1, s2       : t_step;
    signal eng_idle     : std_logic;

    -- RAMs
    signal o_raddr      : unsigned(c_oab - 1 downto 0);
    signal o_waddr      : unsigned(c_oab - 1 downto 0);
    signal o_wdata      : t_word;
    signal o_we         : std_logic;
    signal o_q          : std_logic_vector(W-1 downto 0);
    signal t_raddr      : unsigned(c_tab - 1 downto 0);
    signal t_waddr      : unsigned(c_tab - 1 downto 0);
    signal t_wdata      : t_word;
    signal t_we         : std_logic;
    signal t_q          : std_logic_vector(W-1 downto 0);
    signal seq_oaddr    : unsigned(c_oab - 1 downto 0);
    signal seq_taddr    : unsigned(c_tab - 1 downto 0);
    signal e_oaddr      : unsigned(c_oab - 1 downto 0);
    signal e_owdata     : t_word;
    signal e_owe        : std_logic;
    signal e_taddr      : unsigned(c_tab - 1 downto 0);
    signal e_twdata     : t_word;
    signal e_twe        : std_logic;

    -- datapath
    signal prod         : unsigned(2*W-1 downto 0);
    signal mult_b       : t_word;
    signal m_reg        : t_word;
    signal carry        : t_word;
    signal tr, br, pr   : t_word;
    signal ar, ar2      : t_word;
    signal ts           : t_word;
    signal th           : std_logic;
    signal bw, c1, c2   : std_logic;
    signal zf           : std_logic;
    signal acc_x        : unsigned(2*W-1 downto 0);
    signal add_y        : unsigned(W downto 0);
    signal add_z        : unsigned(W downto 0);

    -- CPU side
    type t_cstate is (cs_idle, cs_wait, cs_read);
    signal cstate       : t_cstate;
    signal r_adr        : std_logic_vector(14 downto 2);
    signal r_dat        : std_logic_vector(31 downto 0);
    signal r_we         : std_logic;
    signal r_cmd        : std_logic;
    signal cpu_access   : std_logic;
    signal dat_out      : std_logic_vector(31 downto 0);

    function oaddr(r : t_reg; x : t_index) return unsigned is
    begin
        return r & x;
    end function;
begin
    i_oram: entity work.dsram
    generic map (g_width => W, g_depth => c_oab)
    port map (
        dat_o   => o_q,
        adr_i   => std_logic_vector(o_raddr),
        ena_i   => '1',
        dat_w_i => std_logic_vector(o_wdata),
        adr_w_i => std_logic_vector(o_waddr),
        wre_i   => o_we,
        clock   => clock );

    i_tram: entity work.dsram
    generic map (g_width => W, g_depth => c_tab)
    port map (
        dat_o   => t_q,
        adr_i   => std_logic_vector(t_raddr),
        ena_i   => '1',
        dat_w_i => std_logic_vector(t_wdata),
        adr_w_i => std_logic_vector(t_waddr),
        wre_i   => t_we,
        clock   => clock );

    -- command FIFO
    fifo_full <= count(g_fifo_bits);
    push_data <= r_dat(29 downto 24) & r_dat(21 downto 16) & r_dat(13 downto 8) & r_dat(2 downto 0) when cstate = cs_wait else
                 req.dat_o(29 downto 24) & req.dat_o(21 downto 16) & req.dat_o(13 downto 8) & req.dat_o(2 downto 0);
    pop <= '1' when phase = none and count /= 0 else '0';

    eng_idle <= '1' when phase = none and count = 0 and s1.phase = none and s2.phase = none else '0';

    -- read addresses of the step issued in this cycle
    process(phase, i, j, c_a, c_b, c_d)
    begin
        seq_oaddr <= oaddr(c_a, j);
        seq_taddr <= '0' & j;
        case phase is
        when p_b              => seq_oaddr <= oaddr(c_b, i);
        when p_l2 | p_f1      => seq_oaddr <= oaddr(c_preg, j);
        when p_f2 | p_a2      => seq_oaddr <= oaddr(c_d, j);
        when p_ab             => seq_oaddr <= oaddr(c_b, j); seq_taddr <= '1' & j;
        when p_m              => seq_oaddr <= oaddr(c_sreg, (others => '0'));
        when others           => null;
        end case;
    end process;

    -- accumulate stage arithmetic: the multiply-accumulate sum, and one add/subtract
    -- chain pair for the final subtraction and for ADD/SUB
    process(s2, prod, carry, tr, br, pr, ar2, ts, bw, c1, c2)
        variable ta     : t_word;
        variable pa     : unsigned(2*W-1 downto 0);
        variable a      : t_word;
        variable cin    : unsigned(0 downto 0);
        variable sub    : std_logic;
    begin
        ta := tr;
        pa := prod;
        if s2.phase = p_t1 or s2.phase = p_t2 then
            pa := (others => '0');
            ta := ts;
            if s2.phase = p_t1 and s2.first = '1' then
                ta := (others => '0');
            end if;
        end if;
        acc_x <= pa + ta + carry;

        a := ar2;
        sub := s2.sub;
        cin(0) := c1;
        if s2.phase = p_f1 then
            a := tr;
            sub := '1';
            cin(0) := bw;
        end if;
        if s2.j = 0 then
            cin(0) := '0';
        end if;
        if sub = '0' then
            add_y <= ('0' & a) + ('0' & br) + cin;
        else
            add_y <= ('0' & a) - ('0' & br) - cin;
        end if;
    end process;

    process(s2, add_y, pr, c2)
        variable cin    : unsigned(0 downto 0);
    begin
        cin(0) := c2;
        if s2.j = 0 then
            cin(0) := '0';
        end if;
        if s2.sub = '0' then
            add_z <= ('0' & add_y(W-1 downto 0)) - ('0' & pr) - cin;
        else
            add_z <= ('0' & add_y(W-1 downto 0)) + ('0' & pr) + cin;
        end if;
    end process;

    -- writes, from the step in the accumulate stage
    process(s2, acc_x, add_y, add_z, tr, br, ts, bw, c1, c2, smax)
        variable use_u  : std_logic;
    begin
        e_oaddr  <= oaddr(s2.d, s2.j);
        e_owdata <= br;
        e_owe    <= '0';
        e_taddr  <= '0' & s2.j;
        e_twdata <= acc_x(W-1 downto 0);
        e_twe    <= '0';
        case s2.phase is
        when p_l1 =>
            e_twe <= '1';
            if s2.j = 0 then
                e_oaddr  <= oaddr(c_sreg, (others => '0'));
                e_owdata <= acc_x(W-1 downto 0);
                e_owe    <= '1';
            end if;
        when p_l2 =>
            e_taddr <= '0' & (s2.j - 1);
            if s2.j /= 0 then
                e_twe <= '1';
            end if;
        when p_t2 =>
            e_taddr <= '0' & smax;
            e_twe <= '1';
        when p_f1 =>
            e_owdata <= add_y(W-1 downto 0);
            e_owe <= '1';
        when p_f2 =>
            if ts = 0 and bw = '1' then
                e_owdata <= tr;
            end if;
            e_owe <= '1';
        when p_ab =>
            e_owdata <= add_y(W-1 downto 0);
            e_owe <= '1';
            e_twdata <= add_z(W-1 downto 0);
            e_twe <= '1';
        when p_a2 =>
            if s2.sub = '0' then
                use_u := c1 or not c2;
            else
                use_u := c1;
            end if;
            if use_u = '1' then
                e_owdata <= tr;
            end if;
            e_owe <= '1';
        when p_cpy =>
            e_owe <= '1';
        when others =>
            null;
        end case;
    end process;

    -- RAM port multiplexers: the CPU only reaches the RAMs while the engine is idle
    cpu_access <= '1' when cstate = cs_wait and r_cmd = '0' and eng_idle = '1' else '0';

    process(cpu_access, r_adr, r_we, r_dat, seq_oaddr, seq_taddr, e_oaddr, e_owdata, e_owe, e_taddr, e_twdata, e_twe)
    begin
        o_raddr <= seq_oaddr;
        o_waddr <= e_oaddr;
        o_wdata <= e_owdata;
        o_we    <= e_owe;
        t_raddr <= seq_taddr;
        t_waddr <= e_taddr;
        t_wdata <= e_twdata;
        t_we    <= e_twe;
        if cpu_access = '1' then
            o_raddr <= unsigned(r_adr(c_oab + 1 downto 2));
            o_waddr <= unsigned(r_adr(c_oab + 1 downto 2));
            o_wdata <= unsigned(r_dat(W-1 downto 0));
            o_we    <= '0';
            t_we    <= '0';
            if r_we = '1' and r_adr(14 downto 13) = "00" then
                o_we <= '1';
            elsif r_we = '1' and r_adr(14 downto 13) = "01" then
                o_waddr <= oaddr(c_preg, unsigned(r_adr(SB + 1 downto 2)));
                o_we    <= '1';
                t_waddr <= '1' & unsigned(r_adr(SB + 1 downto 2));
                t_wdata <= unsigned(r_dat(W-1 downto 0));
                t_we    <= '1';
            end if;
        end if;
    end process;

    process(clock)
        variable ma, mb : t_word;
        variable cmd    : std_logic_vector(20 downto 0);
        variable op     : std_logic_vector(2 downto 0);
        variable v_cnt  : unsigned(g_fifo_bits downto 0);
    begin
        if rising_edge(clock) then
            -- sequencer: issues one step per cycle
            s1 <= c_step_none;
            if phase /= none then
                s1 <= (phase => phase, j => j, first => first, sub => c_sub, d => c_d);
            end if;
            s2 <= s1;

            case phase is
            when none =>
                if pop = '1' then
                    cmd := fifo(to_integer(rd_ptr));
                    c_d <= unsigned(cmd(8 downto 3));
                    c_a <= unsigned(cmd(14 downto 9));
                    c_b <= unsigned(cmd(20 downto 15));
                    c_sub <= '0';
                    i <= (others => '0');
                    j <= (others => '0');
                    first <= '1';
                    op := cmd(2 downto 0);
                    case op is
                    when c_op_mul => phase <= p_b;
                    when c_op_add => phase <= p_aa;
                    when c_op_sub => phase <= p_aa; c_sub <= '1';
                    when c_op_cpy => phase <= p_cpy;
                    when others   => phase <= p_zt;
                    end case;
                end if;
            when p_b =>
                phase <= p_l1;
            when p_l1 =>
                if j = smax then phase <= p_t1; else j <= j + 1; end if;
            when p_t1 =>
                phase <= p_m;
                j <= (others => '0');
            when p_m =>
                phase <= p_l2;
            when p_l2 =>
                if j = smax then phase <= p_t2; else j <= j + 1; end if;
            when p_t2 =>
                j <= (others => '0');
                if i = smax then
                    phase <= p_f1;
                else
                    i <= i + 1;
                    first <= '0';
                    phase <= p_b;
                end if;
            when p_aa =>
                phase <= p_ab;
            when p_ab =>
                if j = smax then
                    phase <= p_a2;
                    j <= (others => '0');
                else
                    phase <= p_aa;
                    j <= j + 1;
                end if;
            when p_f1 =>
                if j = smax then phase <= p_f2; j <= (others => '0'); else j <= j + 1; end if;
            when p_f2 | p_a2 | p_cpy | p_zt =>
                if j = smax then phase <= none; j <= (others => '0'); else j <= j + 1; end if;
            end case;

            -- multiply stage
            ma := unsigned(o_q);
            mb := mult_b;
            case s1.phase is
            when p_b =>
                mult_b <= unsigned(o_q);
            when p_m =>
                mb := mp;
            when p_l2 =>
                if s2.phase = p_m then
                    mb := prod(W-1 downto 0);
                else
                    mb := m_reg;
                end if;
            when others =>
                null;
            end case;
            prod <= ma * mb;
            if s1.phase = p_l1 and s1.first = '1' then
                tr <= (others => '0');
            else
                tr <= unsigned(t_q);
            end if;
            br <= unsigned(o_q);
            pr <= unsigned(t_q);
            if s1.phase = p_aa then
                ar <= unsigned(o_q);
            end if;
            if s1.phase = p_ab then
                ar2 <= ar;
            end if;

            -- accumulate stage: registers (RAM writes are combinational, above)
            case s2.phase is
            when p_b | p_m =>
                carry <= (others => '0');
                if s2.phase = p_m then
                    m_reg <= prod(W-1 downto 0);
                end if;
            when p_l1 | p_l2 =>
                carry <= acc_x(2*W-1 downto W);
            when p_t1 =>
                ts <= acc_x(W-1 downto 0);
                th <= acc_x(W);
            when p_t2 =>
                if th = '1' and acc_x(W) = '1' then
                    ts <= to_unsigned(2, W);
                elsif th = '1' or acc_x(W) = '1' then
                    ts <= to_unsigned(1, W);
                else
                    ts <= (others => '0');
                end if;
                th <= '0';
            when p_f1 =>
                bw <= add_y(W);
            when p_ab =>
                c1 <= add_y(W);
                c2 <= add_z(W);
            when p_zt =>
                if br /= 0 then
                    zf <= '0';
                elsif s2.j = 0 then
                    zf <= '1';
                end if;
            when others =>
                null;
            end case;

            -- CPU side
            v_cnt := count;
            if pop = '1' then
                rd_ptr <= rd_ptr + 1;
                v_cnt := v_cnt - 1;
            end if;
            case cstate is
            when cs_idle =>
                if req.ena_o = '1' then
                    r_adr <= req.adr_o(14 downto 2);
                    r_dat <= req.dat_o;
                    r_we  <= req.we_o;
                    r_cmd <= '0';
                    if req.we_o = '1' and req.adr_o(14 downto 13) = "10" and req.adr_o(3 downto 2) = "00" then
                        r_cmd <= '1';
                        if fifo_full = '0' then
                            fifo(to_integer(wr_ptr)) <= push_data;
                            wr_ptr <= wr_ptr + 1;
                            v_cnt := v_cnt + 1;
                        else
                            cstate <= cs_wait;
                        end if;
                    else
                        cstate <= cs_wait;
                    end if;
                end if;
            when cs_wait =>
                if r_cmd = '1' then
                    if fifo_full = '0' then
                        fifo(to_integer(wr_ptr)) <= push_data;
                        wr_ptr <= wr_ptr + 1;
                        v_cnt := v_cnt + 1;
                        cstate <= cs_idle;
                    end if;
                elsif eng_idle = '1' then
                    cstate <= cs_idle;
                    if r_we = '1' then
                        if r_adr(14 downto 13) = "10" then
                            if r_adr(3 downto 2) = "01" then
                                mp <= unsigned(r_dat(W-1 downto 0));
                            elsif r_adr(3 downto 2) = "10" then
                                smax <= resize(unsigned(r_dat(SB downto 0)) - 1, SB);
                            end if;
                        end if;
                    elsif r_adr(14 downto 13) = "00" then
                        cstate <= cs_read;
                    else
                        dat_out <= (others => '0');
                        if r_adr(14 downto 13) = "10" then
                            dat_out(0) <= zf;
                            dat_out(15 downto 8)  <= std_logic_vector(to_unsigned(W, 8));
                            dat_out(23 downto 16) <= std_logic_vector(to_unsigned(SB, 8));
                        end if;
                    end if;
                end if;
            when cs_read =>
                dat_out <= (others => '0');
                dat_out(W-1 downto 0) <= o_q;
                cstate <= cs_idle;
            end case;
            count <= v_cnt;

            if reset = '1' then
                phase  <= none;
                s1     <= c_step_none;
                s2     <= c_step_none;
                wr_ptr <= (others => '0');
                rd_ptr <= (others => '0');
                count  <= (others => '0');
                cstate <= cs_idle;
                smax   <= (others => '1');
                zf     <= '0';
            end if;
        end if;
    end process;

    resp.ena_i <= '1' when cstate = cs_idle else '0';
    resp.dat_i <= dat_out;
end architecture;
