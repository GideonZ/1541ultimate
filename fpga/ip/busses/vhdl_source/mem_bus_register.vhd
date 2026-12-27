library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

library work;
use work.mem_bus_pkg.all;

entity mem_bus_register is
generic (
    g_reg_req   : boolean := true;
    g_reg_resp  : boolean := true );
port (
    clock       : in  std_logic;
    reset       : in  std_logic;
    
    a_req       : in  t_mem_req_32;
    a_resp      : out t_mem_resp_32;
    a_refr_inh  : in  std_logic;

    b_req       : out t_mem_req_32;
    b_resp      : in  t_mem_resp_32;
    b_refr_inh  : out std_logic );
end entity;

architecture rtl of mem_bus_register is
    signal req_c    : t_mem_req_32 := c_mem_req_32_init;
    signal req_s    : t_mem_req_32 := c_mem_req_32_init;
    signal skid_valid   : std_logic := '0';
    signal req_c_inh    : std_logic := '0';
    signal req_s_inh    : std_logic := '0';
    signal got_accepted : std_logic;
    -- In between register blocks
--    signal temp_inh  : std_logic := '0';
--    signal temp_req  : t_mem_req_32;
--    signal temp_resp : t_mem_resp_32;
begin
    -- b_request_register: block
    --     signal req_c    : t_mem_req_32;
    --     signal a_refr_inh_d : std_logic := '0';
    -- begin
    --     -- request register
    --     process(clock)
    --     begin
    --         if rising_edge(clock) then
    --             if req_c.request = '0' or temp_resp.rack = '1' then -- if output_valid = '0' or output_ready = '1' ...
    --                 req_c <= a_req; -- could be new request or none.
    --             end if;
    --             if reset = '1' then
    --                 req_c.request <= '0';
    --             end if;
    --             a_refr_inh_d <= a_refr_inh;
    --         end if;
    --     end process;
        
    --     process(temp_resp, a_req, req_c)
    --     begin
    --         -- Just wire the data
    --         a_resp.data     <= temp_resp.data;
    --         a_resp.dack_tag <= temp_resp.dack_tag;
    
    --         -- Control depends on when the request is loaded into the register
    --         if g_reg_req then
    --             if req_c.request = '0' or temp_resp.rack = '1' then
    --                 a_resp.rack <= a_req.request;
    --                 a_resp.rack_tag <= a_req.tag;
    --             else
    --                 a_resp.rack <= '0';
    --                 a_resp.rack_tag <= (others => '0');
    --             end if;
    --         else -- just wires when the register is not used
    --             a_resp.rack <= temp_resp.rack;
    --             a_resp.rack_tag <= temp_resp.rack_tag;            
    --         end if;        
    --     end process;
    
    --     temp_req <= req_c when g_reg_req else a_req;
    --     temp_inh <= a_refr_inh_d when g_reg_req else a_refr_inh;
    -- end block;

    -- b_response_register: block
    --     signal resp_c   : t_mem_resp_32;    
    -- begin
    --     -- response register
    --     process(clock)
    --     begin
    --         if rising_edge(clock) then
    --             resp_c <= b_resp;
    --         end if;
    --     end process;

    --     process(b_resp, resp_c)
    --     begin
    --         -- default is pass through
    --         temp_resp <= b_resp;
            
    --         if g_reg_resp then
    --             -- use the registered data and data valid
    --             -- Request acknowledge doesn't support registering yet
    --             temp_resp.data     <= resp_c.data;
    --             temp_resp.dack_tag <= resp_c.dack_tag;
    --         end if;
    --     end process;
        
    --     -- Request is not modified
    --     b_req <= temp_req;
    --     b_refr_inh <= temp_inh;
    -- end block;

    -- Skid buffer implementation. The request acknowledge towards side A
    -- (a_resp.rack) only depends on registered state (skid_valid) and on
    -- a_req itself; it does NOT depend on b_resp. This breaks the timing path
    -- from the downstream arbiter / memory controller accept logic back into
    -- all clients of side A. When the output register is occupied and not
    -- accepted, a newly acknowledged request is parked in the skid register.
    got_accepted <= '1' when (b_resp.rack = '1' and b_resp.rack_tag = req_c.tag) else '0';

    process(clock)
        variable v_out_free : boolean;
    begin
        if rising_edge(clock) then
            v_out_free := (req_c.request = '0') or (got_accepted = '1');

            if v_out_free then
                if skid_valid = '1' then
                    req_c     <= req_s;
                    req_c_inh <= req_s_inh;
                    skid_valid <= '0';
                else
                    -- Direct load; a_req is acknowledged (or there is none)
                    req_c     <= a_req;
                    req_c_inh <= a_req.request and a_refr_inh;
                end if;
            elsif skid_valid = '0' and a_req.request = '1' then
                -- Output busy: park the acknowledged request in the skid buffer
                req_s      <= a_req;
                req_s_inh  <= a_refr_inh;
                skid_valid <= '1';
            end if;

            if reset = '1' then
                req_c.request <= '0';
                req_c_inh     <= '0';
                req_s_inh     <= '0';
                skid_valid    <= '0';
            end if;
        end if;
    end process;

    -- If inhibit was active at the moment a request was acknowledged on side A,
    -- extend the refresh inhibit until that request actually got accepted on
    -- side B.
    b_refr_inh <= a_refr_inh or (req_c.request and req_c_inh) or (skid_valid and req_s_inh);

    -- Just wire the data
    a_resp.data     <= b_resp.data;
    a_resp.dack_tag <= b_resp.dack_tag;

    -- Request acknowledge only depends on the (registered) skid state
    a_resp.rack     <= a_req.request when skid_valid = '0' else '0';
    a_resp.rack_tag <= a_req.tag     when skid_valid = '0' else (others => '0');

    b_req <= req_c;
end architecture;
