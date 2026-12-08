#ifndef UVBUSSPIKE_H
#define UVBUSSPIKE_H

#include "uTypedef.h"
#include "uMultask.h"
#include "uUartBase.h"
#include "uVbusProtocol.h"
#include "uCommThread.h"
#include "uDhcp.h"
#include "uConnections.h"
#include "uDns.h"
#include "uDataServer.h"
#if VBUS_TRACE
	#include "uVbusTrace.h"
	#include <stdlib.h>
#endif

/**
 * @brief vBus spike: serves a tree over the vBus protocol
 *
 * @tparam _TprotStream protocol variant (Tvbus485ProtStream, TvbusUdpProtStream)
 * @tparam _Tstream message stream: begin(rx,txIdle), getMessage(), ackMessage(),
 * 		getTxBuffer(); TmessageBufferRX with data[], length, containsAnswer
 * @tparam _Tnet network membership: provides the own address, keepalives and the
 * 		answers to query/whoIs (Tdhcp on the bus, TvbusNetMember on UDP)
 * @tparam _Tclient client part (vbusSpike::TvbusClient, CLIENTS.md 7b): gets the
 * 		messages and events of its own port range, func_error for its connections and
 * 		the members the net role sees; shares buffer, thread and back pressure with the
 * 		server part. Default TnoClient: no client, no code.
 */
template <class _TprotStream, class _Tstream, class _Tnet = Tdhcp<_TprotStream>,
	class _Tclient = vbusSpike::TnoClient<_TprotStream>>
class TvbusSpikeBase : public Tthread, public TmenuHandle
#if SDDS_DYNAMIC_TREE
	, public sdds::TtreeListener
#endif
{
	Tmeta meta() override { return Tmeta{TYPE_ID,0,"NETWORK"}; }
	public:
		typedef _TprotStream TprotStream;

		typedef _Tnet Net;
		typedef _Tclient Client;
		typedef Tconnections<TprotStream> Connections;
		typedef Tdns<TprotStream> Dns;
		typedef TdataServer<TprotStream> DataServer;

		typedef TcommThreadDefs::ThandleMessageRes ThandleMessageRes; 
		//typedef typename _Tstream::TmessageBufferTX TtxBuffer;
		typedef _Tstream Tstream;
		typedef typename TprotStream::t_prot_cs t_prot_cs; 
		typedef typename TprotStream::t_prot_port Tport;
		constexpr static int nCOMM_THREADS = 1;
	protected:
		//handshake events with _Tstream
		Tevent FevRx;
		Tevent FevTxIdle;
		_Tstream* Fstream = nullptr;

		TmenuHandle* Froot = nullptr;
		t_prot_cs Fcs = 0;
		
		TprotStream Fps;

		Net Fnet;
		Connections Fconnections;
		Dns Fdns;
		DataServer FdataServer;
		Client Fclient;
	public:
#if VBUS_TRACE
		/** 1: one line per message sent or received (debug output) */
		sdds_var(Tuint8,trace,0,0)
#endif
		Client& client(){ return Fclient; }

#if SDDS_DYNAMIC_TREE
		/**
		 * nodes of the served tree are removed (e.g. a mirror rebuilt by a client): links
		 * and type answers into the subtree stop, the ports stay open. The other side
		 * learns about it by the tree checksum (keepalive) and links again.
		 */
		void onTreeEvent(sdds::TreeEvent _ev, Tdescr* _node) override {
			if (_ev != sdds::TreeEvent::removing || !_node) return;
			Fconnections.dropWithin(_node);
			FdataServer.dropWithin(_node);
		}
#endif
		Net& netRole(){ return Fnet; }

		/*
		 * Event priorities:
		 * 	- events producing messages 0
		 *  - events for reading messages = 1
		 *  - events for txIdle = 2
		 * 
		 * -> if stream is busy with a message, ignore all producers
		 * -> if a message needs to be answered and stream is busy, ignore incoming messages as well
		 * -> on txIdle handle pending events and if there are no more reset task priority to 0
		 */
		TvbusSpikeBase(TmenuHandle& _root, _Tstream* _stream)
				: FevRx(this,1)
				, FevTxIdle(this,2)		//higher priority for txIdle event
				, Fstream(_stream)
				, Froot(&_root)
			{
				Fstream->begin(&FevRx,&FevTxIdle);
				Fnet.init(this);
#if SDDS_DYNAMIC_TREE
				sdds::TtreeListener::add(*this);
#endif
				Fconnections.init(this);
				FdataServer.init(this);
				Fclient.init(this);
#if VBUS_TRACE && MARKI_DEBUG_PLATFORM == 1
				const char* t = getenv("VBUS_TRACE");
				if (t && t[0] == '1') trace = 1;
#endif

				/**
				 * @brief make network public
				 * 
				 */
				addDescr(&Fnet);
				auto s = _root.find("SYSTEM");
				if (s && s->isStruct())
					static_cast<Tstruct*>(s)->value()->addDescr(this,1);					
			}

	protected:
		//TtxBuffer FtxBuffer;
		
		bool appliedToNet = false;
		bool FtxBusy = false;
		bool txBusy() { return FtxBusy; } void setTxBusy(bool _val) { FtxBusy = _val; }
		virtual void sendMessage(dtypes::uint8* _buf, int size) = 0;
		void sendMessage() {
			Fps.source(Fnet.myAddr());
#if VBUS_TRACE
			traceMessage(true,Fps.buffer(),Fps.length());
#endif
			sendMessage(Fps.buffer(),Fps.length());
		};

#if VBUS_TRACE
		void traceMessage(bool _tx, const dtypes::uint8* _buf, int _len){
			if (trace) vbusSpike::trace::message<TprotStream>(name(),_tx,_buf,_len);
		}
#endif
		void checkSendMessage(){ if (Fps.sendPending()) sendMessage(); }

		void handleMessage(){
			auto port = Fps.port();
			//answers to the client carry its port; err_invalidPort the server port it was about
			if (Client::isClientPort(port)){
				Fclient.handleMessage(Fps);
				return;
			}
			if (Fps.func() == TvbusProtocoll::func_error && Fclient.handleError(Fps) == ThandleMessageRes::handled)
				return;

			if (port == 0){
				if (Fnet.handleMessage(Fps,Fclient) == ThandleMessageRes::handled) return;
				if (Fconnections.handleMessage(Fps) == ThandleMessageRes::handled) return;
				if (Fdns.handleMessage(Fps,Froot) == ThandleMessageRes::handled) return;
				if (FdataServer.handleMessage(Fps,Froot) == ThandleMessageRes::handled) return;
				if (Fclient.handlePort0(Fps) == ThandleMessageRes::handled) return;

			} else{
				auto conn = Fconnections.getConnection(port,Fps.source());
				if (!conn){
					//never answer an error with an error: two spikes that both do not know
					//the port would send err_invalidPort to each other without end
					if (Fps.func() == TvbusProtocoll::func_error) return;
					return Fps.buildErrMsg(TvbusProtocoll::err_invalidPort,port);
				}

				if (FdataServer.handleMessage(Fps,Froot,conn) == ThandleMessageRes::handled) return;
				if (Fconnections.handleMessage(Fps,conn) == ThandleMessageRes::handled) return;
			};
		}

		virtual bool readMessage(typename _Tstream::TmessageBufferRX* _msg){
#if VBUS_TRACE
			traceMessage(false,&_msg->data[0],_msg->length);
#endif
			Fps.init(&_msg->data[0],_msg->length);
			handleMessage();			
			if (Fps.sendPending()){
				if (txBusy()){
					Fps.source(Fnet.myAddr());
					_msg->containsAnswer = true;
					_msg->length = Fps.length();
					setPriority(2,false);	//don't handle messages until we are idle again
					return false;
				}
				sendMessage();
			}
			return true;
		}

		/**
		 * @brief readMessages
		 * Priority management: If a message is given to the stream object the priority is set to 1. 
		 * If there's an answer to be send while txBusy, it is cached into the received message buffer 
		 * and the priority is raised to 2.
		 * 
		 * @return true if all messages have been read and there is no answer to be send
		 * @return false if there is a cached message that needs to be send first
		 */
		bool readMessages(){
			auto msg = Fstream->getMessage();
			if (!msg) return true;

			if (msg->containsAnswer){
				if (txBusy()) return false;
#if VBUS_TRACE
				traceMessage(true,&msg->data[0],msg->length);
#endif
				sendMessage(&msg->data[0],msg->length);
				Fstream->ackMessage(msg);
			}
			
			msg = Fstream->getMessage();
			while (msg){
				if (!readMessage(msg)) return false;
				Fstream->ackMessage(msg);
				msg = Fstream->getMessage();
			}
			return true;
		}

		template <class Thandler>
		constexpr void handleEvMsgRequest(Thandler& _handler, Tevent* _ev){
			if (_handler.execute(_ev,Fps) == Thandler::TexecRes::sendMessage)
				sendMessage();
		}

		/**
		 * @brief this function is called from execute or handleTxIdle
		 * 
		 * @param _ev can be FevRx or events from sub threads
		 */
		void handleEvent(Tevent* _ev){
			if (_ev == &FevRx){
				readMessages();
				return;
			}
			
			auto msgRequest = TcommThreadDefs::msgRequest(_ev);
			auto id = TcommThreadDefs::eventCommId(_ev);
			if (msgRequest){
				/*
				 * this should never happen
				 */
				if (txBusy()){
					FtaskQ.push_first(_ev);	//handle event on next txIdle
					return;
				}
				auto buf = Fstream->getTxBuffer();
				Fps.init(buf->data);

				/**
				 * execute threads with connection
				 * 
				 * for now Dataserver is the only one that deals with connections so we don't
				 * have to check for the ID to match
				 */
				auto portNum = TcommThreadDefs::eventPort(_ev);
				if (Client::isClientPort(portNum)){
					Fclient.execute(_ev,Fps);
				}
				else if (portNum > 0){
					auto conn = Fconnections.getConnection(portNum);
					if (!conn) return;
					FdataServer.execute(_ev,Fps,conn);
				}

				/**
				 * execute threads for port 0
				 */
				else{
					switch (id)
					{
						case DataServer::ID: FdataServer.execute(_ev,Fps); break;
						case Connections::ID: Fconnections.execute(_ev,Fps); break;
						case Net::ID: Fnet.execute(_ev,Fps); break;
					}
				}

				checkSendMessage();

			}
		}

		void handleTxIdle(){
			setTxBusy(false);
		
			//get out if we are busy again
			if (!readMessages()) return;

			do{
				auto ev = FtaskQ.pop();
				if (ev){
					handleEvent(ev);
					ev->afterDispatch();
					//handleCommthreadEvent(static_cast<TcommEvent*>(ev));
				}
				else{
					setPriority(0,false);
					break;
				}
			} while(!txBusy());
		}

		void virtual exec_applyToNet(Tevent* _ev) = 0;

		void execute(Tevent* _ev){
			if (_ev == &FevTxIdle){
				return handleTxIdle();
			}
			else if (isTaskEvent(_ev)){

			}
			else{
				handleEvent(_ev);
			}
		}
};

class TvbusSpike485 : public TvbusSpikeBase<Tvbus485ProtStream,TuartBase>{
	using TvbusSpikeBase::TvbusSpikeBase;

	public:
		TvbusSpike485(TmenuHandle& _root, TuartBase* _stream) 
			: TvbusSpikeBase<Tvbus485ProtStream,TuartBase>(_root,_stream)
		{
		}

	private:

	protected:
		void sendMessage(dtypes::uint8* _buf, int _size) override{
			//disable all events but TxIdle and timeout
			setPriority(1,false);
			setTxBusy(true);
			//setTimeEvent(3000);
			Fstream->write(_buf,_size);
		}

		void exec_applyToNet(Tevent* _ev) override {
		}
};

#endif
