#ifndef UVBUSUDP_H
#define UVBUSUDP_H

/**
 * @file uVbusUdp.h
 * @brief vBus over UDP: serves a tree to the old VBUS PC software (vNetManager,
 * vBrowser, scripts) and to other UDP spikes. PC only (POSIX sockets / WinSock).
 *
 *   TvbusSpikeUdp spike(root,"myAlias");
 *
 * registers at the vNetManager on 127.0.0.1:10011 under the given alias and takes the
 * first free UDP port in 9000..9499 (like the old programs).
 */

#ifdef _WIN32
	#include <winsock2.h>
	#include <ws2tcpip.h>
	typedef int socklen_t;
#else
	#include <sys/socket.h>
	#include <arpa/inet.h>
	#include <netinet/in.h>
	#include <unistd.h>
	#include <fcntl.h>
#endif

#include "uVbusSpike.h"
#include "uVbusNet.h"

namespace vbusSpike{

	/**
	 * @brief minimal non blocking UDP socket for vBus datagrams
	 */
	class TudpSocket{
#ifdef _WIN32
		typedef SOCKET Tsocket;
		static constexpr Tsocket INVALID = INVALID_SOCKET;
#else
		typedef int Tsocket;
		static constexpr Tsocket INVALID = -1;
#endif
		Tsocket Fs = INVALID;
		dtypes::uint16 Fport = 0;

		static sockaddr_in toSockAddr(const TudpAddr& _addr){
			sockaddr_in a;
			memset(&a,0,sizeof(a));
			a.sin_family = AF_INET;
			dtypes::uint8* ip = reinterpret_cast<dtypes::uint8*>(&a.sin_addr.s_addr);
			for (int i = 0; i < 4; i++) ip[i] = _addr.ip(i);
			a.sin_port = htons(_addr.port());
			return a;
		}

		static TudpAddr fromSockAddr(const sockaddr_in& _a, dtypes::uint16 _port){
			const dtypes::uint8* ip = reinterpret_cast<const dtypes::uint8*>(&_a.sin_addr.s_addr);
			return TudpAddr(ip[0],ip[1],ip[2],ip[3],_port);
		}

		void closeSocket(){
			if (Fs == INVALID) return;
#ifdef _WIN32
			closesocket(Fs);
#else
			close(Fs);
#endif
			Fs = INVALID;
		}

	public:
		TudpSocket(){
#ifdef _WIN32
			WSADATA wsa;
			WSAStartup(MAKEWORD(2,2),&wsa);
#endif
		}

		~TudpSocket(){
			closeSocket();
#ifdef _WIN32
			WSACleanup();
#endif
		}

		bool isOpen(){ return Fs != INVALID; }
		dtypes::uint16 port(){ return Fport; }

		/** bind to the first free port in [_first,_last] (0,0: any port) */
		bool open(dtypes::uint16 _first, dtypes::uint16 _last){
			closeSocket();
			for (int port = _first; port <= _last; port++){
				Fs = socket(AF_INET,SOCK_DGRAM,IPPROTO_UDP);
				if (Fs == INVALID) return false;
				sockaddr_in local;
				memset(&local,0,sizeof(local));
				local.sin_family = AF_INET;
				local.sin_addr.s_addr = htonl(INADDR_ANY);
				local.sin_port = htons(static_cast<dtypes::uint16>(port));
				if (bind(Fs,reinterpret_cast<sockaddr*>(&local),sizeof(local)) == 0){
					sockaddr_in bound;
					socklen_t len = sizeof(bound);
					getsockname(Fs,reinterpret_cast<sockaddr*>(&bound),&len);
					Fport = ntohs(bound.sin_port);
#ifdef _WIN32
					u_long nonBlock = 1;
					ioctlsocket(Fs,FIONBIO,&nonBlock);
#else
					fcntl(Fs,F_SETFL,fcntl(Fs,F_GETFL,0) | O_NONBLOCK);
#endif
					return true;
				}
				closeSocket();
			}
			return false;
		}

		/**
		 * @brief own address as seen from _peer: the local interface the system would
		 * use to reach it (127.0.0.1 for a peer on localhost)
		 */
		TudpAddr localAddrTowards(const TudpAddr& _peer){
			TudpAddr res(127,0,0,1,Fport);
			Tsocket s = socket(AF_INET,SOCK_DGRAM,IPPROTO_UDP);
			if (s == INVALID) return res;
			sockaddr_in peer = toSockAddr(_peer);
			if (connect(s,reinterpret_cast<sockaddr*>(&peer),sizeof(peer)) == 0){
				sockaddr_in local;
				socklen_t len = sizeof(local);
				if (getsockname(s,reinterpret_cast<sockaddr*>(&local),&len) == 0)
					res = fromSockAddr(local,Fport);
			}
#ifdef _WIN32
			closesocket(s);
#else
			close(s);
#endif
			return res;
		}

		bool sendTo(const TudpAddr& _dest, const dtypes::uint8* _buf, int _size){
			if (Fs == INVALID) return false;
			sockaddr_in a = toSockAddr(_dest);
			return sendto(Fs,reinterpret_cast<const char*>(_buf),_size,0,
				reinterpret_cast<sockaddr*>(&a),sizeof(a)) == _size;
		}

		/** @return size of the received datagram, 0 if there is none */
		int receive(dtypes::uint8* _buf, int _size){
			if (Fs == INVALID) return 0;
			int n = recvfrom(Fs,reinterpret_cast<char*>(_buf),_size,0,nullptr,nullptr);
			return n > 0 ? n : 0;
		}
	};

	/**
	 * @brief message stream over UDP with the interface the vBus spike expects from a
	 * stream (like TuartBase): one datagram = one message, no com7 framing.
	 * Polls the socket every millisecond.
	 */
	template <int _msgSize, int _nRxBuffers = 8>
	class TudpMessageStream : public Tthread{
		public:
			struct TmessageBufferRX{
				bool containsAnswer = false;
				dtypes::uint16 length = 0;
				dtypes::uint8 data[_msgSize];
			};
			struct TmessageBufferTX{
				dtypes::uint8 data[_msgSize];
			};

		private:
			TudpSocket Fsocket;
			TmessageBufferRX FrxBuffers[_nRxBuffers];
			int FrxRead = 0;		//next buffer to be read by the spike
			int FrxWrite = 0;		//next buffer to be filled from the socket
			TmessageBufferTX FtxBuffer;
			Tevent FevPoll;
			Tevent* FevRx = nullptr;
			Tevent* FevTxIdle = nullptr;
			static constexpr int POLL_TIME = 1;

			void poll(){
				bool received = false;
				while (FrxBuffers[FrxWrite].length == 0){
					auto& buf = FrxBuffers[FrxWrite];
					int n = Fsocket.receive(buf.data,_msgSize);
					if (n <= 0) break;
					buf.length = static_cast<dtypes::uint16>(n);
					FrxWrite = (FrxWrite + 1) % _nRxBuffers;
					received = true;
				}
				//also if messages are still waiting (safety net: never leave them unread)
				if ((received || getMessage()) && FevRx) FevRx->signal();
			}

		public:
			TudpMessageStream(){
				FevPoll.setOwner(this);
			}

			void execute(Tevent* _ev) override {
				if (_ev == &FevPoll){
					poll();
					FevPoll.setTimeEvent(POLL_TIME);
				}
			}

			TudpSocket& socket(){ return Fsocket; }

			void begin(Tevent* _rx, Tevent* _txIdle){
				FevRx = _rx;
				FevTxIdle = _txIdle;
				FevPoll.setTimeEvent(POLL_TIME);
			}

			TmessageBufferTX* getTxBuffer(){ return &FtxBuffer; }

			TmessageBufferRX* getMessage(){
				auto& buf = FrxBuffers[FrxRead];
				return buf.length > 0 ? &buf : nullptr;
			}

			void ackMessage(TmessageBufferRX* _msg){
				_msg->length = 0;
				_msg->containsAnswer = false;
				FrxRead = (FrxRead + 1) % _nRxBuffers;
			}

			/**
			 * sends at once. No txIdle: the spike never waits for the stream (signalling
			 * txIdle from within the spike's own txIdle handling would get lost).
			 */
			void send(const TudpAddr& _dest, const dtypes::uint8* _buf, int _size){
				Fsocket.sendTo(_dest,_buf,_size);
			}
	};

	typedef TudpMessageStream<TvbusUdpProtStream::c_max_msg_length> TvbusUdpStream;
	typedef TvbusNetMember<TvbusUdpProtStream> TvbusUdpNet;

	/** base from member: the stream exists before the spike base uses it */
	struct TvbusUdpStreamHolder{
		TvbusUdpStream FudpStream;
	};
}

/**
 * @brief vBus spike on UDP, member of a vNetManager network
 */
class TvbusSpikeUdp : private vbusSpike::TvbusUdpStreamHolder,
	public TvbusSpikeBase<TvbusUdpProtStream,vbusSpike::TvbusUdpStream,vbusSpike::TvbusUdpNet>
{
	typedef TvbusSpikeBase<TvbusUdpProtStream,vbusSpike::TvbusUdpStream,vbusSpike::TvbusUdpNet> Tbase;
	/** own name in SYSTEM: a program may also have a bus spike ("NETWORK") */
	Tmeta meta() override { return Tmeta{TYPE_ID,0,"NETWORK_UDP"}; }

	public:
		static constexpr dtypes::uint16 MANAGER_PORT = 10011;
		static constexpr dtypes::uint16 FIRST_PORT = 9000;
		static constexpr dtypes::uint16 LAST_PORT = 9499;

		/**
		 * @param _root tree to serve
		 * @param _alias name in the net (unique; the manager rejects duplicates, then
		 * 		'_' is appended)
		 * @param _manager address of the vNetManager
		 * @param _firstPort, _lastPort own port: first free one in this range
		 */
		TvbusSpikeUdp(TmenuHandle& _root, const char* _alias,
				vbusSpike::TudpAddr _manager = vbusSpike::TudpAddr(127,0,0,1,MANAGER_PORT),
				dtypes::uint16 _firstPort = FIRST_PORT, dtypes::uint16 _lastPort = LAST_PORT)
			: Tbase(_root,&FudpStream)
		{
			auto& socket = FudpStream.socket();
			socket.open(_firstPort,_lastPort);
			Fnet.alias = _alias;
			Fnet.setAddresses(socket.localAddrTowards(_manager),_manager);
			char host[64] = {0};
			if (gethostname(host,sizeof(host)-1) == 0) Fnet.hostName = host;
			auto my = Fnet.myAddr();
			char addr[32];
			snprintf(addr,sizeof(addr),"%d.%d.%d.%d:%d",my.ip(0),my.ip(1),my.ip(2),my.ip(3),my.port());
			Fnet.address = addr;
		}

		bool isOpen(){ return FudpStream.socket().isOpen(); }
		dtypes::uint16 port(){ return FudpStream.socket().port(); }
		vbusSpike::TvbusUdpNet& net(){ return Fnet; }

	protected:
		void sendMessage(dtypes::uint8* _buf, int _size) override{
			vbusSpike::TudpAddr destiny;
			memcpy(&destiny,&_buf[TvbusUdpProtStream::OFS_DEST],sizeof(destiny));
			//a datagram is sent at once: the spike is never busy (no txBusy, no priority)
			FudpStream.send(Fnet.physicalDestination(destiny),_buf,_size);
		}

		void exec_applyToNet(Tevent* _ev) override { (void)_ev; }
};

#endif
