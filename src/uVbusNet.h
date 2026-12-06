#ifndef UVBUSNET_H
#define UVBUSNET_H

/**
 * @file uVbusNet.h
 * @brief membership in a network of the old VBUS PC software (vNetManager)
 *
 * On UDP this takes the role Tdhcp has on the bus: it provides the own address,
 * sends keepalives and answers query/whoIs. Protocol (see docs/CLIENTS.md):
 *
 *   ping      0xA5 -> 0xA4                  manager on <host>:10011
 *   applyNet  0xA1 memberAddr netName password appName
 *             0xA0 netPort error memberAddr netName
 *   checkOut  0xA3 like applyNet            0xA2 like the apply answer
 *
 * After applying, every message with destination broadcast goes to the net port of
 * the manager, which forwards it to all other members (keepalive, query, whoIs).
 * A whoIs answer goes directly to the asking member, still with destination broadcast
 * in the header.
 */

#include "uVbusProtocol.h"
#include "uCommThread.h"
#include "uTypedef.h"
#include "uMultask.h"

namespace vbusSpike{

	/** state of TvbusNetMember (sdds_enum cannot be used inside a class template) */
	sdds_enum(ping,apply,applied) TvbusNetState;

	template <class TprotStream>
	class TvbusNetMember : public TmenuHandle, public TcommThread<TcommThreadDefs::ID_DHCP>
#if SDDS_DYNAMIC_TREE
		, public sdds::TtreeListener
#endif
	{
		Tmeta meta() override { return Tmeta{TYPE_ID,0,"vNet"}; }
		public:
			typedef typename TprotStream::t_prot_addr Taddr;
			typedef typename TprotStream::t_prot_cs Tcs;
			typedef TcommThreadDefs::ThandleMessageRes ThandleMessageRes;

			static constexpr int func_netPing = 0xA4;
			static constexpr int func_netPingReq = func_netPing | TvbusProtocoll::request;
			static constexpr int func_netApply = 0xA0;
			static constexpr int func_netApplyReq = func_netApply | TvbusProtocoll::request;
			static constexpr int func_netCheckOut = 0xA2;
			static constexpr int func_netCheckOutReq = func_netCheckOut | TvbusProtocoll::request;

			static constexpr int err_nameAlreadyExists = 0x16;

			//timing in ms like the old software (uAppFrame.pas)
			static constexpr int KEEP_ALIVE_TIME = 8000;
			static constexpr int PING_RETRY_TIME = 1000;
			static constexpr int APPLY_RETRY_TIME = 100;
			static constexpr int APPLY_TRIES = 10;
			/** nothing from the manager or the net for this time -> apply again */
			static constexpr int RECONNECT_TIME = 30000;

			typedef TvbusNetState Tstate;

			sdds_struct(
				sdds_var(Tstring,alias,sdds::opt::saveval,"sdds")
				sdds_var(Tstring,netName,sdds::opt::saveval,"default")
				sdds_var(Tstate,state,sdds::opt::readonly)
				sdds_var(Tstring,address,sdds::opt::readonly,"")
				sdds_var(Tstring,hostName,sdds::opt::readonly,"")
				sdds_var(Tuint16,treeCS,sdds::opt::readonly,1)
			)

		private:
			Tevent Ftimer;		//state machine: ping, apply, reconnect watchdog
			Tevent FevKa;		//keepalive
			int Ftries = 0;
			bool FqueryPending = false;	//query after applying: all members answer with a keepalive

			TmenuHandle* Ftree = nullptr;	//the tree served (treeCS), nullptr: all trees
			Taddr FmyAddr = Taddr::null();
			Taddr FmngAddr = Taddr::null();
			Taddr FnetAddr = Taddr::null();
			/** physical destination of the next message with destination broadcast */
			Taddr FbcTarget = Taddr::null();

			void writeNetRequest(TprotStream& _ps, int _func){
				_ps.setHeader(FmngAddr,FmyAddr,0,_func);
				_ps.writeVal(FmyAddr);
				_ps.writeString(netName.c_str());
				_ps.writeString("");				//password, never used
				_ps.writeString(alias.c_str());
				_ps.setSendPending();
			}

			/** keepalive and whoIs answer: treeCS, alias, hostName, netName */
			void writeAppInfo(TprotStream& _ps, int _func){
				_ps.setHeader(TprotStream::ADDR_BROADCAST(),FmyAddr,0,_func);
				_ps.writeVal(static_cast<Tcs>(treeCS));
				_ps.writeString(alias.c_str());
				_ps.writeString(hostName.c_str());
				_ps.writeString(netName.c_str());
				_ps.setSendPending();
			}

			/** anything from the manager or other members: the net is alive */
			void netAlive(){
				if (state == Tstate::e::applied) Ftimer.setTimeEvent(RECONNECT_TIME);
			}

			void handleApplyAnswer(TprotStream& _ps){
				typename TprotStream::t_prot_port port;
				dtypes::uint8 error;
				Taddr memberAddr;
				if (!_ps.readVal(port) || !_ps.readVal(error) || !_ps.readVal(memberAddr)) return;
				if (memberAddr != FmyAddr || state != Tstate::e::apply) return;

				if (error == 0){
					FnetAddr = TudpAddr(FmngAddr.ip(0),FmngAddr.ip(1),FmngAddr.ip(2),FmngAddr.ip(3),port);
					state = Tstate::e::applied;
					FqueryPending = true;
					FevKa.setTimeEvent(0);
					Ftimer.setTimeEvent(RECONNECT_TIME);
				}
				else if (error == err_nameAlreadyExists){
					//like the old software: append '_' and apply again
					alias += "_";
					Ftries = 0;
					Ftimer.setTimeEvent(0);
				}
				else{
					state = Tstate::e::ping;
					Ftimer.setTimeEvent(PING_RETRY_TIME);
				}
			}

			void handleWhoIsReq(TprotStream& _ps){
				if (state != Tstate::e::applied) return;
				if (!(_ps.readString() == alias)) return;
				FbcTarget = _ps.source();
				writeAppInfo(_ps,TvbusProtocoll::dhcp_whoIs);
			}

		public:
			TvbusNetMember(){
#if SDDS_DYNAMIC_TREE
				sdds::TtreeListener::add(*this);
#endif
			}

#if SDDS_DYNAMIC_TREE
			/**
			 * structure of the served tree changed: tell the clients with a new checksum
			 * (they relink). Other trees of the program (e.g. the mirror of a client)
			 * do not count once setTree was called. Neither do the children a struct
			 * gets while it is being loaded (partly loaded tree): nobody could see
			 * them before, nothing changes for the clients.
			 */
			void onTreeEvent(sdds::TreeEvent _ev, Tdescr* _node) override {
				if (_ev != sdds::TreeEvent::added && _ev != sdds::TreeEvent::removing) return;
				if (Ftree && !(_node && _node->isWithin(Ftree))) return;
				if (_ev == sdds::TreeEvent::added && _node && _node->parent() && _node->parent()->childrenPending()) return;
				treeCS = static_cast<dtypes::uint16>(treeCS + 1);
			}
#endif

			/** the tree this member serves (treeCS counts only its changes) */
			void setTree(TmenuHandle* _tree){ Ftree = _tree; }

			void init(Tthread* _thread){
				initEvent(Ftimer,_thread);
				initEvent(FevKa,_thread);
				setMsgRequest(&Ftimer,true);
				setMsgRequest(&FevKa,true);
				state = Tstate::e::ping;
				Ftimer.setTimeEvent(0);
			}

			/** own address and the address of the manager (ip:10011) */
			void setAddresses(const Taddr _myAddr, const Taddr _mngAddr){
				FmyAddr = _myAddr;
				FmngAddr = _mngAddr;
			}

			Taddr myAddr(){ return FmyAddr; }
			Taddr netAddr(){ return FnetAddr; }
			bool applied(){ return state == Tstate::e::applied; }

			/**
			 * @brief where a message with the given header destination has to be sent
			 * broadcast: to the net port of the manager, or to the member that asked
			 * for whoIs
			 */
			Taddr physicalDestination(const Taddr _destiny){
				if (!_destiny.isBroadcast()) return _destiny;
				Taddr res = FbcTarget.isNull() ? FnetAddr : FbcTarget;
				FbcTarget = Taddr::null();
				return res;
			}

			/** build a checkOut request (e.g. before the program ends) */
			bool buildCheckOut(TprotStream& _ps){
				if (state != Tstate::e::applied) return false;
				writeNetRequest(_ps,func_netCheckOutReq);
				return true;
			}

			ThandleMessageRes handleMessage(TprotStream& _ps){
				TnoMemberListener l;
				return handleMessage(_ps,l);
			}

			/**
			 * @brief report a member of the net to a listener: keepalive/whoIs answer
			 * (alive; an empty alias comes from the old USB host when a module restarts),
			 * checkOut (leave). The read position is restored.
			 */
			template <class Tlistener>
			void reportMember(TprotStream& _ps, Tlistener& _l){
				auto pos = _ps.readPos();
				if (_ps.func() == func_netCheckOutReq){
					//memberAddr, netName, password, appName
					Taddr member;
					if (_ps.readVal(member)){
						_ps.readString();
						_ps.readString();
						auto app = _ps.readString();
						_l.onMember(TmemberEvent::leave,member,0,app);
					}
				}
				else{
					Tcs cs = 0;
					if (_ps.readVal(cs)){
						auto alias = _ps.readString();
						_l.onMember(alias.length() ? TmemberEvent::alive : TmemberEvent::restart,_ps.source(),cs,alias);
					}
				}
				_ps.setReadPos(pos);
			}

			/** handle a message for port 0 and tell _l about the members of the net */
			template <class Tlistener>
			ThandleMessageRes handleMessage(TprotStream& _ps, Tlistener& _l){
				if (Tlistener::WANTS_MEMBERS){
					switch(_ps.func()){
						case TvbusProtocoll::dhcp_ka:
						case TvbusProtocoll::dhcp_whoIs:
						case func_netCheckOutReq:
							reportMember(_ps,_l);
							break;
					}
				}
				switch(_ps.func()){
					case func_netPing:
						if (state == Tstate::e::ping){
							state = Tstate::e::apply;
							Ftries = 0;
							Ftimer.setTimeEvent(0);
						}
						netAlive();
						break;

					case func_netApply:
						handleApplyAnswer(_ps);
						break;

					case func_netCheckOut:
					case func_netCheckOutReq:	//another member left the net
						netAlive();
						break;

					case TvbusProtocoll::dhcp_queryReq:
						netAlive();
						if (state == Tstate::e::applied)
							FevKa.setTimeEvent(1 + Trandom::gen() % 50);
						break;

					case TvbusProtocoll::dhcp_whoIsReq:
						netAlive();
						handleWhoIsReq(_ps);
						break;

					case TvbusProtocoll::dhcp_ka:
					case TvbusProtocoll::dhcp_whoIs:
						netAlive();		//list of members: client, step 7b
						break;

					default: return ThandleMessageRes::notMyBusiness;
				}
				return ThandleMessageRes::handled;
			}

			void execute(Tevent* _ev, TprotStream& _ps){
				if (_ev == &FevKa){
					if (state != Tstate::e::applied) return;
					if (FqueryPending){
						//like the old programs after applying: the members of the net report
						//themselves with a keepalive (the manager passes the broadcast on)
						FqueryPending = false;
						_ps.setHeader(TprotStream::ADDR_BROADCAST(),FmyAddr,0,TvbusProtocoll::dhcp_queryReq);
						_ps.setSendPending();
						FevKa.setTimeEvent(1);		//then the own keepalive
						return;
					}
					writeAppInfo(_ps,TvbusProtocoll::dhcp_ka);
					FevKa.setTimeEvent(KEEP_ALIVE_TIME);
					return;
				}

				if (_ev != &Ftimer) return;
				switch (state){
					case Tstate::e::ping:
						_ps.setHeader(FmngAddr,FmyAddr,0,func_netPingReq);
						_ps.setSendPending();
						Ftimer.setTimeEvent(PING_RETRY_TIME);
						break;

					case Tstate::e::apply:
						if (Ftries++ >= APPLY_TRIES){
							state = Tstate::e::ping;
							Ftimer.setTimeEvent(0);
							break;
						}
						writeNetRequest(_ps,func_netApplyReq);
						Ftimer.setTimeEvent(APPLY_RETRY_TIME);
						break;

					case Tstate::e::applied:
						//nothing from the net for RECONNECT_TIME: manager restarted?
						state = Tstate::e::ping;
						Ftimer.setTimeEvent(0);
						break;
				}
			}
	};

}

#endif
