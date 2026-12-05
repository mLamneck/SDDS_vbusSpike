#ifndef UCOMMTHREAD_H
#define UCOMMTHREAD_H

#include "uMultask.h"
#include "uStrings.h"

/*
class TcommEvent : public Tevent{
	using Tevent::Tevent;
	public:
		int id(){ return Fid; } void setId( int _id ) { Fid = _id; }
		constexpr bool msgRequest() { return FmsgRequest; }
		void setMsgRequest(bool _val){ FmsgRequest = _val; }
		void trigger(){ setTimeEvent(0); }
	private:
		dtypes::uint8 Fid;
		bool FmsgRequest = false;
};
*/

class TcommThreadDefs{
	public:
		constexpr static int MSG_REQ_FLAG = 0x80;

		constexpr static int ID_DHCP = 5;
		constexpr static int ID_CONNECTIONS = 6;
		constexpr static int ID_DATASERVER = 7;
		enum class ThandleMessageRes : int {handled, notMyBusiness};

		/**
		 * @brief usage of generic eventArg
		 * 
		 * byte0 = id of commThread
		 * byte1 = msgRequest (the thread with this event wants to send a message)
		 * word1 = port number
		 */
		static void eventCommId(Tevent* _ev, const dtypes::uint8 _val){ _ev->args.byte0 = _val; }
		static dtypes::uint8 eventCommId(Tevent* _ev){ return _ev->args.byte0; }
		static void setMsgRequest(Tevent* _ev, const dtypes::uint8 _val){ _ev->args.byte1 = _val; }
		static dtypes::uint8 msgRequest(Tevent* _ev){ return _ev->args.byte1; }
		static void eventPort(Tevent* _ev, dtypes::uint16 _val){ _ev->args.word1 = _val; }
		static dtypes::uint16 eventPort(Tevent* _ev){ return _ev->args.word1; }
};

namespace vbusSpike{
	/** what the net role (Tdhcp, TvbusNetMember) saw of another member */
	enum class TmemberEvent : dtypes::uint8 {
		alive,		//keepalive or whoIs answer (alias, address, tree checksum)
		restart,	//the member (re)starts: dhcp request on the bus, empty alias from the old USB host
		leave		//the member left the net (checkOut)
	};

	/**
	 * listener of the net role for the members of the net (a vBus client). The default
	 * wants nothing: the net role does not even read the messages for it (no code).
	 */
	struct TnoMemberListener{
		static constexpr bool WANTS_MEMBERS = false;
		template <class Taddr>
		void onMember(TmemberEvent _ev, const Taddr& _addr, dtypes::uint16 _treeCS, TsubStringRef& _alias){
			(void)_ev; (void)_addr; (void)_treeCS; (void)_alias;
		}
	};

	/**
	 * @brief client part of a vBus spike: none (default). The interface a client
	 * (TvbusClient, client/uVbusClient.h) offers the spike; everything here is empty
	 * or constant false, so a spike without client has no code for it.
	 */
	template <class TprotStream>
	struct TnoClient : public TnoMemberListener{
		typedef typename TprotStream::t_prot_port Tport;
		typedef TcommThreadDefs::ThandleMessageRes ThandleMessageRes;
		/** messages with this port in the header and events with this port are the client's */
		static constexpr bool isClientPort(const Tport _port){ return ((void)_port, false); }
		void init(Tthread* _thread){ (void)_thread; }
		/** message to a client port */
		ThandleMessageRes handleMessage(TprotStream& _ps){ (void)_ps; return ThandleMessageRes::notMyBusiness; }
		/** func_error with a port outside the client range (err_invalidPort: server port of a connection) */
		ThandleMessageRes handleError(TprotStream& _ps){ (void)_ps; return ThandleMessageRes::notMyBusiness; }
		/** message to port 0 nobody else handled (e.g. bootloader notification) */
		ThandleMessageRes handlePort0(TprotStream& _ps){ (void)_ps; return ThandleMessageRes::notMyBusiness; }
		/** event with a port in the client range: may write a message into _ps */
		void execute(Tevent* _ev, TprotStream& _ps){ (void)_ev; (void)_ps; }
	};
}

template <int _ID>
class TcommThread : public TcommThreadDefs{
	public:
		constexpr static int ID = _ID;

		constexpr static bool isHandler(Tevent* _ev){ return _ev->args.byte0 == ID; }
		constexpr static void initEvent(Tevent& _ev, Tthread* _owner){
			_ev.args.byte0 = ID;
			_ev.setOwner(_owner);
		}

		void trigger(Tevent& _ev){
			_ev.setTimeEvent(0);
		}

};

#endif