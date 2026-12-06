#ifndef UVBUSTRACE_H
#define UVBUSTRACE_H

/**
 * @file uVbusTrace.h
 * @brief one line per vBus message sent or received (debug output, VBUS_TRACE)
 *
 *   <ms> vbus <spike> rx|tx <dst> <- <src> port <port> func <func> <name> | <payload hex>
 *
 * Built without printf (works on every platform); written with debug::write.
 * A first step: a general logging concept (levels, targets, per component) is open.
 */

#include "uVbusProtocol.h"

namespace vbusSpike{
namespace trace{

	/** a line being built, cut at its end */
	class Tline{
		static constexpr int SIZE = 256;
		char Fbuf[SIZE];
		int Flen = 0;
		public:
			Tline(){ Fbuf[0] = '\0'; }
			const char* c_str(){ return Fbuf; }
			void put(char _c){
				if (Flen >= SIZE-1) return;
				Fbuf[Flen++] = _c;
				Fbuf[Flen] = '\0';
			}
			void put(const char* _s){ while (_s && *_s) put(*_s++); }
			void hex(dtypes::uint32 _v, int _digits){
				static const char* HEX = "0123456789ABCDEF";
				for (int i = _digits-1; i>=0; i--) put(HEX[(_v >> (i*4)) & 0x0F]);
			}
			void dec(dtypes::uint32 _v){
				char d[10];
				int n = 0;
				do { d[n++] = static_cast<char>('0' + _v % 10); _v /= 10; } while (_v && n < 10);
				while (n) put(d[--n]);
			}
			void addr(const T485addr& _a){ hex(_a.raw(),2); }
			void addr(const TudpAddr& _a){
				for (int i = 0; i<4; i++){ dec(_a.ip(i)); put(i<3 ? '.' : ':'); }
				dec(_a.port());
			}
	};

	inline const char* funcName(dtypes::uint8 _func){
		switch (_func){
			case TvbusProtocoll::dhcp_queryReq: return "query";
			case TvbusProtocoll::dhcp_set: return "dhcp_set";
			case TvbusProtocoll::dhcp_req: return "dhcp_req";
			case TvbusProtocoll::dhcp_whoIs: return "whoIs";
			case TvbusProtocoll::dhcp_whoIsReq: return "whoIs_req";
			case TvbusProtocoll::dhcp_ka: return "keepalive";
			case TvbusProtocoll::dhcp_imServer: return "imServer";
			case TvbusProtocoll::port_open: return "port_open_req";
			case TvbusProtocoll::port_open & ~TvbusProtocoll::request: return "port_open";
			case TvbusProtocoll::port_close: return "port_close_req";
			case TvbusProtocoll::port_close & ~TvbusProtocoll::request: return "port_close";
			case TvbusProtocoll::port_ka: return "port_ka";
			case TvbusProtocoll::dns: return "dns";
			case TvbusProtocoll::dns_req: return "dns_req";
			case TvbusProtocoll::ds_type: return "type";
			case TvbusProtocoll::ds_type_req: return "type_req";
			case TvbusProtocoll::ds_link: return "link";
			case TvbusProtocoll::ds_link_req: return "link_req";
			case TvbusProtocoll::ds_fpdw: return "fpdw";
			case TvbusProtocoll::ds_fpdw_req: return "fpdw_req";
			case TvbusProtocoll::ds_fpdr: return "fpdr";
			case TvbusProtocoll::ds_fpdr_req: return "fpdr_req";
			case TvbusProtocoll::func_error: return "error";
			case TvbusProtocoll::bl_notification: return "bl_notification";
			case 0xA0: return "net_apply";
			case 0xA1: return "net_apply_req";
			case 0xA2: return "net_checkOut";
			case 0xA3: return "net_checkOut_req";
			case 0xA4: return "net_ping";
			case 0xA5: return "net_ping_req";
			default: return "?";
		}
	}

	/** write one line for a message (_maxPayload bytes of payload at most) */
	template <class TprotStream>
	void message(const char* _spike, bool _tx, const dtypes::uint8* _buf, int _len, int _maxPayload = 48){
		Tline l;
		l.dec(sdds::sysTime::tickCount());
		l.put(" vbus ");
		l.put(_spike);
		l.put(_tx ? " tx " : " rx ");
		if (_len < TprotStream::HEADER_SIZE){
			l.put("short message, ");
			l.dec(static_cast<dtypes::uint32>(_len));
			l.put(" bytes");
		}
		else{
			TprotStream ps;
			ps.init(const_cast<dtypes::uint8*>(_buf),static_cast<typename TprotStream::TmessageSize>(_len));
			l.addr(ps.destiny());
			l.put(" <- ");
			l.addr(ps.source());
			l.put(" port ");
			l.hex(ps.port(),sizeof(typename TprotStream::t_prot_port)*2);
			l.put(" func ");
			l.hex(ps.func(),2);
			l.put(' ');
			l.put(funcName(ps.func()));
			l.put(" |");
			int n = _len - TprotStream::HEADER_SIZE;
			for (int i = 0; i<n && i<_maxPayload; i++){
				l.put(' ');
				l.hex(_buf[TprotStream::HEADER_SIZE + i],2);
			}
			if (n > _maxPayload) l.put(" ...");
		}
		debug::write("%s\n",l.c_str());
	}

}
}

#endif
