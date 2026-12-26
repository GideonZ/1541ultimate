--------------------------------------------------------------------------------
-- Gideon's Logic B.V. - Copyright 2026
--
-- Description: Connects OpenOCD to the simulated CPU, through the JTAG port of
--              the FPGA (generic g_vendor). See run.sh.
--------------------------------------------------------------------------------
library ieee;
use ieee.std_logic_1164.all;

package jtag_poll_pkg is
    impure function jtag_poll(port_nr : integer; tdo : integer) return integer;
    attribute foreign : string;
    attribute foreign of jtag_poll : function is "VHPIDIRECT jtag_poll";
end package;

package body jtag_poll_pkg is
    impure function jtag_poll(port_nr : integer; tdo : integer) return integer is
    begin
        assert false report "jtag_poll: library not loaded" severity failure;
        return -2;
    end function;
end package body;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
library std;
use std.textio.all;

library work;
use work.core_pkg.all;
use work.mem_bus_pkg.all;
use work.io_bus_pkg.all;
use work.jtag_poll_pkg.all;

library ecp5u;

entity tb_jtag_cosim is
generic (
    g_vendor     : string := "xilinx";
    g_port       : natural := 9824;
    g_forwarding : boolean := true;
    g_half_tck   : time := 50 ns );
end entity;

architecture test of tb_jtag_cosim is
    signal clock        : std_logic := '0';
    signal reset        : std_logic := '1';
    signal io_req       : t_io_req;
    signal io_resp      : t_io_resp := c_io_resp_init;
    signal mem_req      : t_mem_req_32;
    signal mem_resp     : t_mem_resp_32 := c_mem_resp_32_init;
    signal dmi_req      : t_dmi_req;
    signal dmi_resp     : t_dmi_resp;
    signal tck, tdi     : std_logic := '0';
    signal tms          : std_logic := '1';
    signal tdo          : std_logic;
    signal done         : boolean := false;
begin
    clock <= not clock after 10 ns when not done else '0'; -- 50 MHz
    reset <= '1', '0' after 200 ns;

    i_cpu: entity work.rvlite_wrapper
    generic map (
        g_start_addr   => X"00000000",
        g_bootrom      => false,
        g_line_icache  => true,
        g_dcache       => true,
        g_forwarding   => g_forwarding,
        g_debug        => true )
    port map (
        clock          => clock,
        reset          => reset,
        io_req         => io_req,
        io_resp        => io_resp,
        io_busy        => open,
        mem_req        => mem_req,
        mem_resp       => mem_resp,
        snoop_req      => mem_req,
        snoop_resp     => mem_resp,
        dmi_req        => dmi_req,
        dmi_resp       => dmi_resp );

    r_xilinx: if g_vendor = "xilinx" generate
        i_pins: entity work.JTAG_SIME2
        generic map ( PART_NAME => "7A50T" )
        port map ( TDO => tdo, TCK => tck, TDI => tdi, TMS => tms );

        i_tap: entity work.jtag_tap_xilinx
        port map ( clock, dmi_req, dmi_resp );
    end generate;

    r_lattice: if g_vendor = "lattice" generate
        i_pins: entity ecp5u.jtagg_pins
        port map ( tck, tms, tdi, tdo );

        i_tap: entity work.jtag_tap_lattice
        port map ( clock, dmi_req, dmi_resp );
    end generate;

    r_altera: if g_vendor = "altera" generate
        i_tap: entity work.jtag_tap_altera
        port map ( tck, tms, tdi, tdo, clock, dmi_req, dmi_resp );
    end generate;

    p_jtag: process
        variable pins   : integer;
        variable v      : unsigned(2 downto 0);
        variable tdo_i  : integer;
    begin
        wait until reset = '0';
        loop
            tdo_i := 0;
            if to_x01(tdo) = '1' then
                tdo_i := 1;
            end if;
            pins := jtag_poll(g_port, tdo_i);
            exit when pins = -2;
            if pins = -1 then
                wait for 1 us;
            else
                v := to_unsigned(pins, 3);
                tck <= v(2);
                tms <= v(1);
                tdi <= v(0);
                wait for g_half_tck;
            end if;
        end loop;
        report "OpenOCD disconnected at " & time'image(now);
        done <= true;
        wait;
    end process;

    -- I/O: address 16 is the UART
    p_io: process(clock)
        variable l : line;
    begin
        if rising_edge(clock) then
            io_resp <= c_io_resp_init;
            if io_req.read = '1' or io_req.write = '1' then
                io_resp.ack <= '1';
            end if;
            if io_req.write = '1' and io_req.address = 16 then
                if io_req.data = X"0A" then
                    writeline(output, l);
                else
                    write(l, character'val(to_integer(unsigned(io_req.data))));
                end if;
            end if;
        end if;
    end process;

    -- 64 KB of memory; one request at a time per clock, latency 3
    mem_resp.rack     <= mem_req.request;
    mem_resp.rack_tag <= mem_req.tag when mem_req.request = '1' else X"00";

    p_mem: process(clock)
        type t_mem is array(0 to 16383) of std_logic_vector(31 downto 0);
        variable mem        : t_mem := (0 => X"0000006F", others => X"00000000"); -- endless loop
        variable req1, req2 : t_mem_req_32 := c_mem_req_32_init;
        variable index      : natural;
    begin
        if rising_edge(clock) then
            mem_resp.dack_tag <= X"00";
            mem_resp.data     <= X"00000000";
            if req2.request = '1' then
                index := to_integer(req2.address(15 downto 2));
                if req2.read_writen = '1' then
                    mem_resp.dack_tag <= req2.tag;
                    mem_resp.data     <= mem(index);
                else
                    for b in 0 to 3 loop
                        if req2.byte_en(b) = '1' then
                            mem(index)(8*b+7 downto 8*b) := req2.data(8*b+7 downto 8*b);
                        end if;
                    end loop;
                end if;
            end if;
            req2 := req1;
            req1 := mem_req;
        end if;
    end process;
end architecture;
