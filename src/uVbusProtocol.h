#ifndef UVBUSPROTOCOL_H
#define UVBUSPROTOCOL_H

#include "uPlatform.h"
#include <uMemoryUtils.h>
#include "uTypedef.h"

/**
 * VBUS_TYPE_REQ_PER_CONNECTION
 * 1: every connection has its own type thread: type requests on a server port are
 * 	answered in parallel (scripts on the PC link to many structs at once; one answer
 * 	message every 10 ms adds up to seconds when they have to wait for each other).
 * 	Type requests on port 0 use the server's type thread as before.
 * 0: one type thread per server, a second request gets err_serverBusy (little RAM:
 * 	no type state in every connection).
 * The same for all instances of a build. Default: 1 on the PC, 0 elsewhere.
 */
#ifndef VBUS_TYPE_REQ_PER_CONNECTION
	#if MARKI_DEBUG_PLATFORM == 1
		#define VBUS_TYPE_REQ_PER_CONNECTION 1
	#else
		#define VBUS_TYPE_REQ_PER_CONNECTION 0
	#endif
#endif

/**
 * VBUS_TRACE
 * 1: the spike can write one line per message sent or received (uVbusTrace.h); on
 * 	and off with the variable "trace" in its menu (start value: environment variable
 * 	VBUS_TRACE=1 on the PC). Default: 1 on the PC, 0 elsewhere (no code, no variable).
 */
#ifndef VBUS_TRACE
	#if MARKI_DEBUG_PLATFORM == 1
		#define VBUS_TRACE 1
	#else
		#define VBUS_TRACE 0
	#endif
#endif

/**
 * VBUS_STRING_BUFFER
 * 1: a string written over its link in pieces is collected in a buffer of the
 * 	connection (heap) and written to the node when it is complete: a lost piece leaves
 * 	the old value. 0: the pieces are put together in the node itself (no RAM); after a
 * 	lost piece the node keeps a part of the new value, unreported, until the next
 * 	complete write. Default: 1 on the PC, 0 elsewhere.
 */
#ifndef VBUS_STRING_BUFFER
	#if MARKI_DEBUG_PLATFORM == 1
		#define VBUS_STRING_BUFFER 1
	#else
		#define VBUS_STRING_BUFFER 0
	#endif
#endif

class TvbusProtocoll{
	public:
		/**  */
		static constexpr dtypes::uint8 fLAST_MSG = 0x80;

		/** fields in ctrl byte */
		static constexpr dtypes::uint8 ctrl_addrSizeMask = 0x03;
		static constexpr dtypes::uint8 ctrl_arrayFlag = 0x20;

		/** func */
		
		static constexpr auto request = 0x01;

		static constexpr auto dhcp_firstFunc = 0x00;
		static constexpr auto dhcp_queryReq = 0x00 | request;		
		static constexpr auto dhcp_set = 0x02;
		static constexpr auto dhcp_req = 0x02 | request;
		static constexpr auto dhcp_whoIs = 0x04;
		static constexpr auto dhcp_whoIsReq = 0x04 | request;
		static constexpr auto dhcp_ka = 0x06;
		static constexpr auto dhcp_imServer = 0x08;
		static constexpr auto dhcp_lastFunc = 0x09;

		static constexpr auto port_open = 0x0A | request;
		static constexpr auto port_close = 0x0C | request;
		static constexpr auto port_ka = 0x0E;

		static constexpr auto dns = 0x18;
		static constexpr auto dns_req = dns | request;

		//server funtions
		static constexpr auto ds_type = 0x20;
		static constexpr auto ds_type_req = 0x20 | request;
		static constexpr auto ds_link = 0x22;
		static constexpr auto ds_link_req = ds_link | request;
		static constexpr auto ds_fpdw = 0x24;
		static constexpr auto ds_fpdw_req = ds_fpdw | request;
		static constexpr auto ds_fpdr = 0x26;
		static constexpr auto ds_fpdr_req = ds_fpdr | request;

		static constexpr auto func_error = 0xFE;

		//Bootloader Functions
		static constexpr auto bl_notification 		= 0x60;
		static constexpr auto bl_enterProgMode 		= 0x62;
		static constexpr auto bl_enterProgModeReq 	= bl_enterProgMode | request;
		static constexpr auto bl_read 				= 0x64;
		static constexpr auto bl_read_req			= bl_read | request;
		static constexpr auto bl_write 				= 0x66;
		static constexpr auto bl_write_req			= bl_write | request;
		static constexpr auto bl_error 				= 0x68;

		//bootloader error codes
		static constexpr auto bl_err_invAddr 		= 1;
		static constexpr auto bl_err_invCS 			= 2;
		static constexpr auto bl_err_invPacketSize	= 3;
		static constexpr auto bl_err_invProgMode	= 4;
		static constexpr auto bl_err_progFailed		= 5;

		/**
		 * @brief Error codes
		 * This list defines all relevant error codes. 
		 * Some codes are commented out because they are not used in this codebase, 
		 * but they are used in other hardware implementations that share the same protocol. 
		 * Including them here (commented) avoids ambiguity and helps ensure compatibility across systems.
		 */
		static constexpr auto err_serverBusy 		= 0xFF;
		static constexpr auto err_invalidPort 		= 0xFE;
		static constexpr auto err_invalidPath 		= 0xFD;
		/*
		static constexpr auto err_noConnAvail 		= 0xFC;		//does this event exist? It was replaced somewhen by err_noMorePorts???					
		static constexpr auto err_outOfMemory 		= 0xFB;					
		static constexpr auto err_noMoreEvents 		= 0xFA;					

		static constexpr auto err_pointerNil		= 249;		//0xF9		
		static constexpr auto err_WrongArrayAccess	= 248;		//0xF8
		static constexpr auto err_outOfData		    = 247;		//0xF7
		static constexpr auto err_EOF				= 246;		//0xF6
		static constexpr auto err_NoneOfMyBusiness	= 245;		//0xF5
		static constexpr auto err_notAllowed		= 244;		//0xF4
		static constexpr auto err_timeout			= 243;		//0xF3
		static constexpr auto err_invalidEvID		= 242;		//0xF2
		static constexpr auto err_servNotInstalled	= 241;		//0xF1
		*/
		static constexpr auto err_invalidLinkTime	= 0xF0;
		/*
		static constexpr auto err_portAccessDenied	= 239;		//0xEF		port/id don´t match in close port request
		static constexpr auto err_NoHandler			= 238;		//0xEE
		static constexpr auto err_hashMismatch		= 237;		//0xED
		*/
		static constexpr auto err_noMorePorts 		= 0xEC;
		
		/**new error codes only in this codebase */
		static constexpr auto err_invalidAddress	= 0xA0;
		static constexpr auto err_noClientPort		= 0x9F;
		/** the path goes into a struct that is being loaded (mirror of a client): ask again */
		static constexpr auto err_loading			= 0x9E;
};


namespace vbusSpike{
	/**
	 * @brief node address on the 485 bus (1 byte on the wire)
	 *
	 * Implicitly constructible from uint8 because the bus code (Dhcp, Bootloader,
	 * stimulus, tests) works with plain byte addresses.
	 */
	class T485addr{
		dtypes::uint8 Fval;
		public:
			T485addr() = default;
			constexpr T485addr(const dtypes::uint8 _val) : Fval(_val) {}
			static constexpr T485addr broadcast() { return T485addr(0xFF); }
			static constexpr T485addr null() { return T485addr(0); }
			constexpr bool isBroadcast() const { return Fval == 0xFF; }
			constexpr bool isNull() const { return Fval == 0; }
			constexpr dtypes::uint8 raw() const { return Fval; }
			constexpr bool operator==(const T485addr _other) const { return Fval == _other.Fval; }
			constexpr bool operator!=(const T485addr _other) const { return Fval != _other.Fval; }
	};
	static_assert(sizeof(T485addr) == 1, "T485addr must match the wire size");

	/**
	 * @brief node address on UDP: IPv4 + port (6 bytes on the wire, little endian)
	 *
	 * Stored as a byte array: no padding, same byte order on every platform.
	 * No implicit conversion from integers.
	 */
	class TudpAddr{
		static constexpr int SIZE = 6;
		dtypes::uint8 Fbytes[SIZE];
		public:
			TudpAddr() = default;
			constexpr TudpAddr(const dtypes::uint8 _ip0, const dtypes::uint8 _ip1,
					const dtypes::uint8 _ip2, const dtypes::uint8 _ip3, const dtypes::uint16 _port)
				: Fbytes{_ip0, _ip1, _ip2, _ip3,
					static_cast<dtypes::uint8>(_port & 0xFF), static_cast<dtypes::uint8>(_port >> 8)} {}
			static constexpr TudpAddr broadcast() { return TudpAddr(0xFF,0xFF,0xFF,0xFF,0xFFFF); }
			static constexpr TudpAddr null() { return TudpAddr(0,0,0,0,0); }
			constexpr dtypes::uint8 ip(const int _idx) const { return Fbytes[_idx]; }
			constexpr dtypes::uint16 port() const {
				return static_cast<dtypes::uint16>(Fbytes[4] | (Fbytes[5] << 8));
			}
			//not constexpr: loops in constexpr functions need C++14 (AVR builds with C++11)
			bool operator==(const TudpAddr& _other) const { return memcmp(Fbytes,_other.Fbytes,SIZE) == 0; }
			bool operator!=(const TudpAddr& _other) const { return !(*this == _other); }
			bool isBroadcast() const { return *this == broadcast(); }
			bool isNull() const { return *this == null(); }
	};
	static_assert(sizeof(TudpAddr) == 6, "TudpAddr must match the wire size");

	/**
	 * @brief protocol variant on the 485 bus: 1 byte addresses, ports and path entries
	 */
	struct T485variant{
		typedef T485addr t_addr;
		typedef dtypes::uint8 t_port;
		typedef dtypes::uint8 t_path_entry;
		typedef dtypes::uint8 TbufferPos;
		static constexpr int MAX_MSG_LENGTH = 32;
		/** FPDW request: client port followed by a message counter */
		static constexpr bool FPDW_HAS_MSGCNT = false;
		/** type requests may come on an open server port (header port != 0) */
		static constexpr bool TYPE_REQ_ON_PORT = false;
	};

	/**
	 * @brief protocol variant on UDP (old VBUS PC software): IPv4:port addresses,
	 * 16 bit ports and path entries.
	 *
	 * Messages up to 1024 bytes: the old software reads frames up to 1025 bytes and
	 * sends long enums in one message itself. Only messages to a module behind the old
	 * USB host would have to be small; a UDP server is never in that path.
	 */
	struct TudpVariant{
		typedef TudpAddr t_addr;
		typedef dtypes::uint16 t_port;
		typedef dtypes::uint16 t_path_entry;
		typedef dtypes::uint16 TbufferPos;
		static constexpr int MAX_MSG_LENGTH = 1024;
		static constexpr bool FPDW_HAS_MSGCNT = true;
		static constexpr bool TYPE_REQ_ON_PORT = true;
	};
}


template <class _Tvariant>
class TvbusProtStream : public sdds::memUtils::TbufferStream{
	public:
		typedef TvbusProtStream<_Tvariant> TprotStream;
		typedef _Tvariant Tvariant;

		/* typedefs for protocoll */
		typedef dtypes::uint8 uint8;
		typedef uint8 t_prot_ctrl;
		typedef typename Tvariant::t_addr t_prot_addr;
		typedef typename Tvariant::t_port t_prot_port;
		typedef dtypes::uint8 t_path_length;
		typedef typename Tvariant::t_path_entry t_path_entry;
		typedef uint8 t_prot_func;
		typedef dtypes::uint16 t_prot_cs;
		typedef dtypes::uint8 t_prot_error;
		typedef dtypes::uint8 t_prot_msgCnt;
		typedef dtypes::uint8 t_prot_type;
		static int constexpr PATH_ENTRY_MAX = dtypes::high<t_path_entry>();
		
		typedef TbinLocator<t_path_length, t_path_entry> BinLocator;

		typedef typename Tvariant::TbufferPos TbufferPos;
		typedef TbufferPos TmessageSize;

		/* others*/
		static int constexpr c_max_msg_length = Tvariant::MAX_MSG_LENGTH;
		static_assert(c_max_msg_length <= dtypes::high<TbufferPos>(), "TbufferPos too small for the message length");
	
		static int constexpr OFS_CTRL = 0;
		static int constexpr OFS_DEST = OFS_CTRL + sizeof(t_prot_ctrl);
		static int constexpr OFS_SRC = OFS_DEST + sizeof(t_prot_addr);
		static int constexpr OFS_PORT = OFS_SRC + sizeof(t_prot_addr);
		static int constexpr OFS_FUNC = OFS_PORT + sizeof(t_prot_port);
		static int constexpr HEADER_SIZE = OFS_FUNC + sizeof(t_prot_func);

		static int constexpr OFS_MSG_CNT = HEADER_SIZE;
		static int constexpr OFS_NTH_ITEM = OFS_MSG_CNT + sizeof(t_prot_msgCnt);

		constexpr static t_prot_addr ADDR_BROADCAST() { return t_prot_addr::broadcast(); }
		constexpr static bool isBroadcast(const t_prot_addr _addr){ return _addr.isBroadcast(); }

	private:
		//flag to be set after writing a message into buffer.
		bool FsendPending = false;
	public:
		constexpr bool sendPending(){ return FsendPending; }
		constexpr void setSendPending(){ FsendPending = true; }		

		constexpr void init(uint8* _buffer){
			sdds::memUtils::TbufferStream::init(_buffer,c_max_msg_length);
			Fbuffer = static_cast<uint8*>(_buffer);
			FreadPos = HEADER_SIZE;
			FwritePos = HEADER_SIZE;
			FsendPending = false;
		}

		void init(uint8* _buffer, TmessageSize _size){
			init(_buffer);
			FbytesAvailableForRead = _size;
		}

		//constexpr void ctrl(const t_prot_ctrl _val) { writeValToOfs<OFS_CTRL>(_val); }
		constexpr void ctrl(const t_prot_ctrl _val) { writeValToOfs<OFS_CTRL>(_val | (sizeof(t_prot_addr)-1) ); }
		constexpr t_prot_ctrl ctrl() { return readValFromOfs<t_prot_ctrl, OFS_CTRL>(); }

		void destiny(const t_prot_addr _val) { writeValToOfs<t_prot_addr,OFS_DEST>(_val); }
		constexpr t_prot_addr destiny() { return readValFromOfs<t_prot_addr, OFS_DEST>(); }

		void source(const t_prot_addr _val) { writeValToOfs<t_prot_addr,OFS_SRC>(_val); }
		constexpr t_prot_addr source() { return readValFromOfs<t_prot_addr, OFS_SRC>(); }

		void port(const t_prot_port _val) { writeValToOfs<t_prot_port,OFS_PORT>(_val); }	//typed: the uint8 overload would truncate 16 bit ports
		constexpr t_prot_port port() { return readValFromOfs<t_prot_port, OFS_PORT>(); }

		constexpr void func(const t_prot_func _val) { writeValToOfs<OFS_FUNC>(_val); }
		constexpr t_prot_func func() { return readValFromOfs<t_prot_func, OFS_FUNC>(); }

		constexpr void msgCnt(const t_prot_msgCnt _val) { writeValToOfs<OFS_MSG_CNT>(_val); }
		constexpr t_prot_msgCnt msgCnt() { return readValFromOfs<t_prot_msgCnt, OFS_MSG_CNT>(); }

		constexpr bool writeCs(const t_prot_cs _val){ return writeVal(_val); }
		constexpr bool writePort(const t_prot_port _val){ return writeVal(_val); }
		constexpr bool writeMsgCnt(const t_prot_msgCnt _val){ return writeVal(_val); }

		bool writePathEntry(const t_path_entry _val){ return writeVal(_val); }

		constexpr TsubStringRef readString(){
			TsubStringRef s;
			dtypes::uint8 len;
			if (!readVal(len)) return s;
			if (len > bytesAvailableForRead()) return s;
			s.init((char*)&Fbuffer[FreadPos],len);
			FreadPos+=len;
			return s;
		}

		constexpr TsubStringRef getText(){
			TsubStringRef s;
			s.init((char*)&Fbuffer[FreadPos],bytesAvailableForRead());
			return s;
		}

		constexpr bool writeString(const char* _str, uint8 strLen, bool _withLength = true){
			if (_withLength){
				if (!hasSpaceFor(strLen+1)) return false;
				Fbuffer[FwritePos++] = strLen;
			}
			//the string may come from the same buffer (answer built over the request)
			memmove(&Fbuffer[FwritePos],_str,strLen);
			FwritePos += strLen;
			return true;
		}

		constexpr bool writeString(const char* _str, bool _withLength = true){ return writeString(_str,strlen(_str),_withLength); }
		constexpr bool writeString(TsubStringRef& _str, bool _withLength = true){ return writeString(_str.c_str(),_str.length(),_withLength); }

		constexpr void setReturnHeader(const t_prot_port _port=0){
			destiny(source());
			//source(_src);
			port(_port);
			func(func() & (~TvbusProtocoll::request));
		}

		constexpr void setHeader(const t_prot_addr _destiny, const t_prot_addr _source, const t_prot_port _port, const t_prot_func _func){
			ctrl(0);
			destiny(_destiny);
			source(_source);
			port(_port);
			func(_func);
		}

		constexpr void setHeader(const t_prot_addr _destiny, const t_prot_port _port, const t_prot_func _func){
			ctrl(0);
			destiny(_destiny);
			port(_port);
			func(_func);
		}

		constexpr void buildErrMsg(const t_prot_error _err, const t_prot_port _port){
			setHeader(source(),destiny(),_port,TvbusProtocoll::func_error);
			FwritePos = HEADER_SIZE;
			writeVal(_err);
			setSendPending();
		}

		constexpr TbufferPos length() { return FwritePos; }

		/** error for a path BinLocator could not resolve: loading (partly loaded tree) or invalid */
		static t_prot_error pathError(typename BinLocator::Tresult _res){
#if SDDS_DYNAMIC_TREE
			if (_res == BinLocator::Tresult::isPending) return TvbusProtocoll::err_loading;
#endif
			(void)_res;
			return TvbusProtocoll::err_invalidPath;
		}
};

/**
 * toDo: make msgSize dependend on Tuart somehow. Now it's independend and we get a problem
 * If we change the buffer size in Tuart to a lower number compared to the 32 here.
 */
typedef TvbusProtStream<vbusSpike::T485variant> Tvbus485ProtStream;
typedef TvbusProtStream<vbusSpike::TudpVariant> TvbusUdpProtStream;

#endif
