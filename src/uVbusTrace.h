#ifndef UVBUSTRACE_H
#define UVBUSTRACE_H

/**
 * @file uVbusTrace.h
 * @brief one line per vBus message sent or received (debug output, VBUS_TRACE)
 *
 *   rx|tx <hh:mm:ss.zzz> vbus <spike> <dst> <- <src> port <port> func <func> <name> | <payload hex>
 *
 * Time: time of day on the PC, else time since the start. The text of a dns request
 * is shown in quotes after the hex bytes of its binary part.
 * Built without printf (works on every platform); written with debug::write, or given
 * to the function set with setOutput (e.g. a trace area on a console screen).
 * A first step: a general logging concept (levels, targets, per component) is open.
 */

#include "uVbusProtocol.h"
#if MARKI_DEBUG_PLATFORM
	#include <chrono>
	#include <ctime>
#endif

namespace vbusSpike{
namespace trace{

	/** receives one finished line (without line end), in the thread of the spike */
	typedef void (*Toutput)(const char* _line);

	/** the output set with setOutput, nullptr: debug::write */
	inline Toutput& output(){
		static Toutput o = nullptr;
		return o;
	}

	/** send the trace lines of all spikes to _output (nullptr: back to debug::write) */
	inline void setOutput(Toutput _output){ output() = _output; }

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
			/** at least _digits digits (leading zeros) */
			void dec(dtypes::uint32 _v, int _digits){
				dtypes::uint32 lim = 1;
				for (int i = 1; i<_digits; i++){
					lim *= 10;
					if (_v < lim) put('0');
				}
				dec(_v);
			}
			/** hh:mm:ss.zzz */
			void time(dtypes::uint32 _h, dtypes::uint32 _m, dtypes::uint32 _s, dtypes::uint32 _ms){
				dec(_h,2); put(':'); dec(_m,2); put(':'); dec(_s,2); put('.'); dec(_ms,3);
			}
			/** printable characters as they are, others as \xHH */
			void text(const dtypes::uint8* _p, int _n){
				for (int i = 0; i<_n; i++){
					if (_p[i] >= 0x20 && _p[i] < 0x7F && _p[i] != '"' && _p[i] != '\\') put(static_cast<char>(_p[i]));
					else{ put('\\'); put('x'); hex(_p[i],2); }
				}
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

	/** time of day on the PC, else time since the start */
	inline void putTime(Tline& _l){
#if MARKI_DEBUG_PLATFORM
		auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
		std::time_t s = static_cast<std::time_t>(ms / 1000);
		std::tm* t = std::localtime(&s);
		if (t){
			_l.time(static_cast<dtypes::uint32>(t->tm_hour),static_cast<dtypes::uint32>(t->tm_min),
				static_cast<dtypes::uint32>(t->tm_sec),static_cast<dtypes::uint32>(ms % 1000));
			return;
		}
#endif
		dtypes::uint32 up = sdds::sysTime::tickCount();
		_l.time(up / 3600000,(up / 60000) % 60,(up / 1000) % 60,up % 1000);
	}

	/**
	 * bytes of a dns request before its text (client port, binary path), -1: not a
	 * complete dns request
	 */
	template <class TprotStream>
	int dnsTextOfs(const dtypes::uint8* _payload, int _n){
		int ofs = sizeof(typename TprotStream::t_prot_port);
		if (_n < ofs + static_cast<int>(sizeof(typename TprotStream::t_path_length))) return -1;
		typename TprotStream::t_path_length len = 0;
		memcpy(&len,_payload + ofs,sizeof(len));
		ofs += sizeof(len) + len*sizeof(typename TprotStream::t_path_entry);
		return ofs <= _n ? ofs : -1;
	}

	/** write one line for a message (_maxPayload bytes of payload at most) */
	template <class TprotStream>
	void message(const char* _spike, bool _tx, const dtypes::uint8* _buf, int _len, int _maxPayload = 48){
		Tline l;
		l.put(_tx ? "tx " : "rx ");
		putTime(l);
		l.put(" vbus ");
		l.put(_spike);
		l.put(' ');
		if (_len < TprotStream::HEADER_SIZE){
			l.put("short message, ");
			l.dec(static_cast<dtypes::uint32>(_len));
			l.put(" bytes");
		}
		else{
			TprotStream ps;
			ps.init(const_cast<dtypes::uint8*>(_buf),static_cast<typename TprotStream::TmessageSize>(_len));
			if (ps.destiny().isBroadcast())
				return;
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
			const dtypes::uint8* payload = _buf + TprotStream::HEADER_SIZE;
			int textOfs = ps.func() == TvbusProtocoll::dns_req ? dnsTextOfs<TprotStream>(payload,n) : -1;
			int nHex = textOfs >= 0 ? textOfs : n;
			for (int i = 0; i<nHex && i<_maxPayload; i++){
				l.put(' ');
				l.hex(payload[i],2);
			}
			if (nHex > _maxPayload) l.put(" ...");
			if (textOfs >= 0){
				l.put(" \"");
				l.text(payload + textOfs,n - textOfs);
				l.put('"');
			}
		}
		if (output())
			output()(l.c_str());
		else
			debug::write("%s\n",l.c_str());
	}

}
}

#endif
