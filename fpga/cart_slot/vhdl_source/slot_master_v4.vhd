library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

library work;
use work.dma_bus_pkg.all;

entity slot_master_v4 is
generic (
    g_start_in_stopped_state    : boolean := false );
port (
    clock           : in  std_logic;
    reset           : in  std_logic;

    -- Cartridge pins
    DMAn            : out std_logic := '1';
    BA              : in  std_logic := '0';
    RWn_in          : in  std_logic;
    RWn_out         : out std_logic;
    RWn_tri         : out std_logic;
    
    ADDRESS_out     : out std_logic_vector(15 downto 0);
    ADDRESS_tri_h   : out std_logic;
    ADDRESS_tri_l   : out std_logic;
    
    DATA_in         : in  std_logic_vector(7 downto 0);
    DATA_out        : out std_logic_vector(7 downto 0) := (others => '1');
    DATA_tri        : out std_logic;

    -- timing inputs
    vic_cycle       : in  std_logic;
    dma_data_out    : in  std_logic;
    phi2_recovered  : in  std_logic;
    phi2_tick       : in  std_logic;
    prepare_dma     : in  std_logic;
    do_sample_addr  : in  std_logic;
    do_sample_io    : in  std_logic;
    do_io_event     : in  std_logic;
    reu_dma_n       : in  std_logic := '1';
    cmd_if_freeze   : in  std_logic := '0';
        
    -- request from the memory controller to do a cycle on the cart bus
    dma_req         : in  t_dma_req;
    dma_resp        : out t_dma_resp;

    -- system control
    stop_cond       : in  std_logic_vector(1 downto 0);
    c64_stop        : in  std_logic; -- condition to start looking for a stop moment
    c64_stopped     : out std_logic ); -- indicates that stopping has succeeded

end slot_master_v4;    

architecture gideon of slot_master_v4 is
    signal dma_n_i      : std_logic := '1';
    type t_byte_array is array(natural range <>) of std_logic_vector(7 downto 0);
    signal data_d       : t_byte_array(0 to 7);
    signal addr_out     : std_logic_vector(15 downto 0) := (others => '1');
    signal drive_ah     : std_logic;
    signal drive_al     : std_logic;
    signal dma_ack_i    : std_logic;
    signal rwn_out_i    : std_logic;
    signal reu_active   : std_logic;
    signal cmd_if_active: std_logic;
    constant match_ptrn : std_logic_vector(1 downto 0) := "01"; -- read from left to right
    signal rwn_hist     : std_logic_vector(3 downto 0);
    signal ba_count     : integer range 0 to 15;
    signal c64_stopped_i: std_logic;
    
    attribute keep : string;
    attribute keep of rwn_hist : signal is "true";

    type   t_state is (idle, stopped, access_c64, wait_vic );
    signal state     : t_state;
    
    signal dma_rack     : std_logic;
    signal dma_reread   : std_logic := '0';
    signal phi2_rec_d   : std_logic := '0';
    signal end_of_cycle : std_logic;

    -- Sharing the bus with the VIC, as a 17xx does it.
    --
    -- Everything is decided once per cycle, at prepare_dma: BA then has the value of the
    -- cycle that is about to start. t_pace is what the cycle before has left behind.
    --
    --  pace        BA high in the next cycle    BA low in the next cycle
    --  ----------  ---------------------------  --------------------------------------------
    --  running     any access                   none                             -> lost
    --  written     any access                   one more, not the last write,    -> lost
    --                                           and a read only for the REU
    --  half_way    any access                   only the last write of a swap    -> kept
    --  kept        any access                   none; after a bad line's length  -> lost
    --  lost        any access, but instead of   none
    --              the write of a swap its
    --              read is done again
    --
    --  With BA high the next pace is 'written' after a write, else 'running'. A read during
    --  which BA has gone low leaves 'half_way'. BA is looked at just before the cycle ends;
    --  right after it, it can already have the value of the next one.
    --
    -- The PLA does not select I/O for a read while BA is low. A 17xx does that read all the
    -- same, but the others need what is in the I/O chip, such as the keyboard scan of the menu.
    --
    -- 'kept' and 'lost' tell if a byte of a swap that was read before the pause can still be
    -- used. The first write of a copy to the C64 is seen on the bus in the first cycle with
    -- BA low, although it is done after the pause.
    type   t_pace is (running, written, half_way, kept, lost);
    signal pace         : t_pace := running;
    constant c_bad_line : natural := 43;
    signal low_count    : integer range 0 to c_bad_line := 0;

    type   t_action is (do_nothing, do_access, do_reread, do_wait, do_show);
    signal action       : t_action;
begin
    p_action: process(dma_req, state, pace, BA)
        variable swap_write, copy_write : boolean;
    begin
        swap_write := dma_req.read_writen = '0' and dma_req.swap = '1';
        copy_write := dma_req.read_writen = '0' and dma_req.swap = '0';

        if state /= stopped or dma_req.request = '0' then
            action <= do_nothing;
        elsif BA = '1' then
            if swap_write and pace = lost then
                action <= do_reread;
            else
                action <= do_access;
            end if;
        elsif pace = written and not (copy_write and dma_req.last = '1') and
              (dma_req.read_writen = '0' or dma_req.reu = '1') then
            action <= do_access;
        elsif pace = half_way and swap_write and dma_req.last = '1' then
            action <= do_access;
        elsif pace = running and copy_write and dma_req.first = '1' then
            action <= do_show;
        else
            action <= do_wait;
        end if;
    end process;

    p_pace: process(clock)
    begin
        if rising_edge(clock) then
            phi2_rec_d <= phi2_recovered;
            if prepare_dma = '1' then
                if BA = '1' then
                    low_count <= 0;
                    if action = do_access and dma_req.read_writen = '0' then
                        pace <= written;
                    else
                        pace <= running;
                    end if;
                else
                    if low_count /= c_bad_line then
                        low_count <= low_count + 1;
                    end if;
                    case pace is
                        when running | written => pace <= lost;
                        when half_way          => pace <= kept;
                        when kept              => if low_count = c_bad_line then pace <= lost; end if;
                        when lost              => null;
                    end case;
                end if;
            elsif state = access_c64 and do_sample_io = '1' and phi2_recovered = '1' and
                rwn_out_i = '1' and BA = '0' then
                pace <= half_way;
            end if;
        end if;
    end process;

    end_of_cycle <= phi2_rec_d and not phi2_recovered;

    process(clock)
        variable stop : boolean;
    begin
        if rising_edge(clock) then
            data_d(0) <= DATA_in;
            data_d(1 to 7) <= data_d(0 to 6);
            dma_rack  <= '0';
            dma_reread <= '0';
            
            -- consecutive write counter (match counter)
            if do_sample_addr='1' and phi2_recovered='1' then -- count CPU cycles only (sample might become true for VIC cycles)
                -- the following statement detects a bad line. VIC wants bus. We just wait in line until VIC is done,
                -- by pulling DMA low halfway the bad line. This is the safest method.
                if BA='0' then
                    if ba_count /= 15 then
                        ba_count <= ba_count + 1;
                    end if;
                else
                    ba_count <= 0;
                end if;

                -- the following statement detects a rw/n pattern, that indicates that it's safe to pull dma low
                rwn_hist <= rwn_hist(rwn_hist'high-1 downto 0) & RWn_in;
            end if;            

            case stop_cond is
                when "00"   => stop := (ba_count = 14);
                when "01"   => stop := (rwn_hist(match_ptrn'range) = match_ptrn);
                when others => stop := true;
            end case;

            case state is
            when idle =>
                dma_ack_i <= dma_req.request and dma_req.read_writen; -- do not serve DMA requests when machine is not stopped
                dma_rack  <= dma_req.request;
                
                if reu_dma_n='0' then
                    reu_active <= '1';
                    dma_n_i <= '0';
                    state <= stopped;
                elsif cmd_if_freeze='1' then
                    cmd_if_active <= '1';
                    dma_n_i <= '0';
                    state <= stopped;
                elsif c64_stop='1' and do_io_event='1' then
                    if stop then
                        dma_n_i <= '0';
                        state <= stopped;
                        c64_stopped_i <= '1';
                    end if;
                end if;
                
            when stopped =>
                dma_ack_i <= '0';
                rwn_out_i <= '1';
                addr_out <= X"FFFF"; --(15 downto 14) <= "00"; -- always in a safe area
                if prepare_dma='1' and action /= do_nothing then
                    DATA_out  <= dma_req.data;
                    addr_out  <= std_logic_vector(dma_req.address);
                    case action is
                        when do_access =>
                            dma_rack   <= '1';
                            rwn_out_i  <= dma_req.read_writen;
                            state      <= access_c64;
                        when do_reread =>
                            dma_rack   <= '1';
                            dma_reread <= '1';
                            state      <= access_c64;
                        when do_show =>
                            rwn_out_i  <= '0';
                            state      <= wait_vic;
                        when others =>
                            state      <= wait_vic;
                    end case;
                elsif reu_active='1' and reu_dma_n='1' and do_io_event='1' then
                    dma_n_i  <= '1';
                    reu_active <= '0';
                    state   <= idle;
                elsif cmd_if_active='1' and cmd_if_freeze='0' and do_io_event='1' then
                    dma_n_i  <= '1';
                    cmd_if_active <= '0';
                    state   <= idle;
                elsif c64_stopped_i = '1' and c64_stop = '0' and do_io_event='1' then
                    if stop then
                        c64_stopped_i <= '0';
                        dma_n_i  <= '1';
                        state   <= idle;
                    end if;
                end if;
          
            when access_c64 =>
                -- DAMN, THIS TOOK ME LONG!! LOOK AT THE PLA EQUATIONS!!!!!!
                -- FOR READS, THE IO RANGE IS NOT SELECTED WHENEVER BA IS INACTIVE!!!!
                -- MEANING THAT IN THE FIRST 3 CYCLES AFTER BA GOES LOW, WHERE AEC STILL
                -- PULSES HIGH (=VALID CYCLES FOR DMA!!), THE MEMORY MAP IS DIFFERENT
                -- THAN FOR WRITES! IN PARTICULAR: I/O IS NOT SELECTED FOR READS!!
                --
                -- !I_O = (_HIRAM  & _CHAREN  & A15  & A14  & !A13  & 
                --             A12  & BA  & !_AEC  & R__W  & _GAME            <-- BA!? FOR READS NO IO SELECT!
                --             # _HIRAM  & _CHAREN  & A15  & A14  & !A13  & 
                --             A12  & !_AEC  & !R__W  & _GAME                 <-  NO BA: WRITES = IO SELECT
                --             # _LORAM  & _CHAREN  & A15  & A14  & !A13  & 
                --             A12  & BA  & !_AEC  & R__W  & _GAME            <-- BA!? FOR READS NO IO SELECT!
                --             # _LORAM  & _CHAREN  & A15  & A14  & !A13  & 
                --             A12  & !_AEC  & !R__W  & _GAME                 <-  NO BA: WRITES = IO SELECT
                --             # _HIRAM  & _CHAREN  & A15  & A14  & !A13  & 
                --             A12  & BA  & !_AEC  & R__W  & !_EXROM  &       <-- BA!? FOR READS NO IO SELECT!
                --             !_GAME 
                --             # _HIRAM  & _CHAREN  & A15  & A14  & !A13  & 
                --             A12  & !_AEC  & !R__W  & !_EXROM  & !_GAME     <-  NO BA: WRITES = IO SELECT
                --             # _LORAM  & _CHAREN  & A15  & A14  & !A13  & 
                --             A12  & BA  & !_AEC  & R__W  & !_EXROM  &       <-- BA!? FOR READS NO IO SELECT!
                --             !_GAME                                   
                --             # _LORAM  & _CHAREN  & A15  & A14  & !A13  & 
                --             A12  & !_AEC  & !R__W  & !_EXROM  & !_GAME     <-  NO BA: WRITES = IO SELECT
                --             # A15  & A14  & !A13  & A12  & BA  &           
                --             !_AEC  & R__W  & _EXROM  & !_GAME              <-- BA!? FOR READS NO IO SELECT!
                --             # A15  & A14  & !A13  & A12  & !_AEC  &          
                --             !R__W  & _EXROM  & !_GAME );                   <-  NO BA: WRITES = IO SELECT

                if end_of_cycle = '1' then
                    dma_ack_i <= '1';
                    state <= stopped;
                end if;

            when wait_vic =>
                if end_of_cycle = '1' then
                    state <= stopped;
                end if;

            when others =>
                null;                    

            end case;

            if reset='1' then
                reu_active <= '0';
                cmd_if_active <= '0';
                if g_start_in_stopped_state then
                    state           <= stopped;
                    dma_n_i         <= '0';
                    c64_stopped_i   <= '1';
                else
                    state           <= idle;
                    dma_n_i         <= '1';
                    c64_stopped_i   <= '0';
                end if;
                rwn_out_i       <= '1';
                addr_out        <= (others => '1');
            end if;
        end if;
    end process;
    
    drive_al <= not dma_n_i and phi2_recovered and not vic_cycle;
    drive_ah <= drive_al;

    c64_stopped   <= c64_stopped_i;

    dma_resp.dack <= dma_ack_i and rwn_out_i; -- only data-acknowledge reads
    dma_resp.rack <= dma_rack;
    dma_resp.reread <= dma_reread;
    dma_resp.data <= data_d(2) when dma_ack_i='1' and rwn_out_i='1' else X"00";
    
    DATA_tri      <= not dma_n_i and dma_data_out and not rwn_out_i;
                               
    ADDRESS_out   <= addr_out;
    ADDRESS_tri_h <= drive_ah;
    ADDRESS_tri_l <= drive_al;
    RWn_tri       <= drive_al;
    RWn_out       <= rwn_out_i;
    DMAn          <= dma_n_i;

end gideon;
