#ifndef UVBUSCLIENT_H
#define UVBUSCLIENT_H

/**
 * @file uVbusClient.h
 * @brief vBus client (CLIENTS.md step 7b): talks to vBus servers as a client
 *
 * Part of a vBus spike (template parameter _Tclient of TvbusSpikeBase): same thread,
 * same message buffer, same back pressure, one own address. Works on the bus (485)
 * and on UDP (TprotStream decides).
 *
 * Members: the net role (Tdhcp, TvbusNetMember) reports keepalives, whoIs answers,
 * restarts and checkOuts (onMember). A member that is silent for MEMBER_TIMEOUT is
 * removed; a restart, another address or another tree checksum rebuilds everything of
 * that member.
 *
 * Connection = one struct (one level) on one member, like the old VBUS software:
 * 	[dns] -> [port_open] -> [types] -> [link] -> active -> [port_close]
 * Errors and timeouts go back to the start of the connection with a back off of
 * RETRY_FIRST ... RETRY_MAX ms (doubled, unlimited). Type requests: on the bus on
 * port 0, one after the other per member; on UDP on the server port, in parallel.
 * Lost type messages are asked for again (gaps), enums come whole or in pieces.
 *
 * Two targets on the same chain:
 * - Mirror (SDDS_DYNAMIC_TREE, heap): mirror(name) gives a dynamic struct, every member
 *   becomes an unloaded struct below it (the mirror itself counts as loading for
 *   MEMBER_SETTLE after the start: an unknown member may still report itself). A struct is loaded when somebody needs its
 *   children (sdds::requestChildren, Tlocator) or observes it; one level at a time,
 *   attached when complete. A text path that stops at an unloaded struct
 *   (sdds::requestPath, e.g. a dns request to the mirror) is loaded along by itself up
 *   to the struct it ends with. A server port nobody needs any more (no link) is taken
 *   over by the next connection to the same member: a menu opened level by level and
 *   observed afterwards goes over one port; a link is closed (with its port) as soon as
 *   its last observer is gone. A struct with observers gets a link over
 *   the range of all observers; link time: on change if one observer wants it (or has no wish), else
 *   the shortest timed wish; entries with limitUpdate get their own timed link.
 *   Strings get their own link while observed, written over it in pieces.
 * - Binding (TvbusBinding): a local static struct, type description compared message
 *   by message, no heap.
 *
 * Incoming values are written without echo (own object events suspended); local
 * changes are written back with ds_link on the server port (readonly entries, structs
 * and strings left out).
 *
 * Heap: only the mirror (dynamic nodes, enum tables, a slot array and buffers while a
 * level or a string is loading). Connections, members and bindings: none.
 */

#include "uTypedef.h"
#include "uMultask.h"
#include "uVbusProtocol.h"
#include "uCommThread.h"
#include "uVbusBinding.h"
#include "uVbusValues.h"
#if SDDS_DYNAMIC_TREE
	#include "uDynTypes.h"
#endif
#include <string.h>

namespace vbusSpike{

	/** timing of the client in ms (a test may shorten it) */
	struct TvbusClientTiming{
		static constexpr int RETRY_FIRST = 200;
		static constexpr int RETRY_MAX = 12000;
		/** answer to port_open, dns, port_close; first data after a link request */
		static constexpr int REPLY_TIMEOUT = 1000;
		/** gap between two type answers (the server sends one every 10 ms) */
		static constexpr int TYPE_TIMEOUT = 500;
		static constexpr int CLOSE_TRIES = 10;
		static constexpr int CLOSE_RETRY = 200;
		/** port keepalive to the server when nothing was sent for this time */
		static constexpr int PORT_KEEPALIVE = 10000;
		/** nothing received on a client port: the connection starts again */
		static constexpr int PORT_TIMEOUT = 60000;
		/** nothing from a member (keepalive every 8 s): it is gone */
		static constexpr int MEMBER_TIMEOUT = 25500;
		/** whoIs for an alias a binding needs */
		static constexpr int WHOIS_TIME = 1000;
		/** housekeeping */
		static constexpr int TICK = 100;
		/**
		 * after the start the list of members is not complete yet (keepalive every 8 s,
		 * the net role asks for them right after applying): a name below the mirror
		 * that is not known gets err_loading instead of err_invalidPath for this long
		 */
		static constexpr int MEMBER_SETTLE = 9000;
		/**
		 * a server port nobody needs any more after loading a level stays open this
		 * long: who opens a struct usually observes it right after (a port with a link
		 * is closed as soon as the last observer is gone)
		 */
		static constexpr int PORT_LINGER = 5000;
	};

	/**
	 * @tparam TprotStream protocol variant (Tvbus485ProtStream, TvbusUdpProtStream)
	 * @tparam N_CONN connections (each one struct level or one string on a member)
	 * @tparam N_MEMBERS members of the net the client keeps track of
	 * @tparam Ttiming timing (TvbusClientTiming)
	 */
	template <class TprotStream, int N_CONN, int N_MEMBERS = 16, class Ttiming = TvbusClientTiming>
	class TvbusClient
#if SDDS_DYNAMIC_TREE
		: public sdds::TtreeListener
#endif
	{
		public:
			typedef typename TprotStream::t_prot_port Tport;
			typedef typename TprotStream::t_prot_addr Taddr;
			typedef typename TprotStream::t_path_entry TpathEntry;
			typedef typename TprotStream::t_path_length TpathLength;
			typedef typename TprotStream::t_prot_cs Tcs;
			typedef typename TprotStream::t_prot_msgCnt TmsgCnt;
			typedef TcommThreadDefs::ThandleMessageRes ThandleMessageRes;
			typedef dtypes::TtickCount TtickCount;

			static constexpr bool WANTS_MEMBERS = true;
			static constexpr int ID = 8;		//TcommThread id in the event arguments (byte0)

			/** client ports: upper half of the port range; the first one for the client itself */
			static constexpr Tport FIRST_PORT = static_cast<Tport>((static_cast<dtypes::uint32>(dtypes::high<Tport>()) + 1) / 2);
			static_assert(N_CONN + 1 < FIRST_PORT, "too many connections for the client port range");
			static constexpr bool isClientPort(const Tport _port){ return _port >= FIRST_PORT; }

			static constexpr int ALIAS_LEN = 31;
			static constexpr int MAX_DEPTH = 8;		//struct levels below a member
			static constexpr int MAX_ITEMS = 256;	//entries of a struct (sdds::TrangeItem)
			static constexpr TpathEntry PATH_ALL = static_cast<TpathEntry>(TprotStream::PATH_ENTRY_MAX);
			static constexpr dtypes::uint8 NO_LINK = 0xFF;

			/** a member of the net (module or program) */
			struct Tmember{
				bool used = false;
				char alias[ALIAS_LEN+1];
				Taddr addr;
				Tcs treeCS = 0;
				TtickCount lastSeen = 0;
				void* typeOwner = nullptr;			//bus: the connection whose type request on port 0 runs
#if SDDS_DYNAMIC_TREE
				sdds::dyn::TdynStruct* mirror = nullptr;
				sdds::dyn::TenumTables enums;
#endif
			};

		private:
			enum class Cstate : dtypes::uint8 { free, idle, dns, open, type, link, active, close };
			enum class Role : dtypes::uint8 { main, timed, string, binding };

			struct Tconn{
				Tevent ev;							//steps, answers, timeouts, back off
				TobjectEvent obj;					//local changes of the target
				Tmember* member = nullptr;
				Tdescr* target = nullptr;			//struct (mirror, binding) or string (mirror)
				TvbusBinding* binding = nullptr;
				Cstate state = Cstate::free;
				Role role = Role::main;
				bool await = false;					//request sent, ev = its timeout
				bool backoff = false;				//ev = end of the back off
				bool pathKnown = false;
				bool wantTypes = false;
				bool typesDone = false;
				bool kaPending = false;
				bool lingering = false;				//server port not needed: closed at lingerStart + PORT_LINGER
				TtickCount lingerStart = 0;
				bool objLinked = false;
				Tport serverPort = 0;
				dtypes::uint16 retry = Ttiming::RETRY_FIRST;
				dtypes::uint8 closeTries = 0;
				TtickCount lastRx = 0;
				TtickCount lastTx = 0;
				//path of the struct below the member (string: path of its struct + its index)
				TpathEntry path[MAX_DEPTH+1];
				dtypes::uint8 pathLen = 0;
				//types
				dtypes::uint8 received[MAX_ITEMS/8];
				dtypes::int16 typeLast = -1;		//index of the last entry, -1: not known yet
				bool reqToEnd = false;
				dtypes::uint16 typeRx = 0;			//answers since the last request
				dtypes::uint16 reqFirst = 0;
				bool enumActive = false;
				dtypes::uint16 enumIdx = 0;
				dtypes::uint16 enumPos = 0;
				dtypes::uint16 enumSep = 0;
				dtypes::uint16 enumSize = 0;
				dtypes::uint8 enumOpt = 0;
				//link: requested and wanted range/time
				bool wantOn = false;
				dtypes::uint8 wantFirst = 0, wantLast = 0, wantTime = 0;
				dtypes::uint8 linkFirst = 0, linkLast = 0, linkTime = NO_LINK;
				//local changes to be written
				dtypes::uint16 wrFirst = 1, wrLast = 0;
				TmsgCnt msgCnt = 0;
#if SDDS_DYNAMIC_TREE
				Tdescr** slots = nullptr;			//entries of the level being loaded
				sdds::dyn::TgrowBuffer buf{1024};	//enum being loaded, string value
				sdds::dyn::TgrowBuffer name{256};	//name of the enum being loaded
				sdds::dyn::TgrowBuffer ahead{255};	//rest of a wanted path below the level being loaded (wantPath)
#endif
				bool hasWrite(){ return wrFirst <= wrLast; }
				bool isReceived(int _i){ return (received[_i >> 3] & (1 << (_i & 7))) != 0; }
				void setReceived(int _i){ received[_i >> 3] |= static_cast<dtypes::uint8>(1 << (_i & 7)); }
				TmenuHandle* menuHandle(){ return static_cast<Tstruct*>(target)->value(); }
			};

			Tthread* Fthread = nullptr;
			Tevent Ftick;
			TtickCount Fstart = 0;		//init(): MEMBER_SETTLE from here
			Tconn Fconns[N_CONN];
			Tmember Fmembers[N_MEMBERS];
			TvbusBinding* Fbindings = nullptr;
			bool Fresetting = false;
#if SDDS_DYNAMIC_TREE
			sdds::dyn::TdynStruct* Froot = nullptr;
#endif

			static TtickCount now(){ return sdds::sysTime::tickCount(); }
			static bool elapsed(TtickCount _since, int _ms){
				return static_cast<dtypes::TtickCount_signed>(now() - _since) >= _ms;
			}

			static void initEvent(Tevent& _ev, Tthread* _thread, Tport _port){
				_ev.setOwner(_thread);
				TcommThreadDefs::eventCommId(&_ev,ID);
				TcommThreadDefs::setMsgRequest(&_ev,true);
				TcommThreadDefs::eventPort(&_ev,_port);
			}

			Tport portOf(Tconn& _c){ return static_cast<Tport>(FIRST_PORT + 1 + (&_c - Fconns)); }
			Tconn* connByPort(Tport _port){
				int idx = static_cast<int>(_port) - FIRST_PORT - 1;
				if (idx < 0 || idx >= N_CONN) return nullptr;
				return &Fconns[idx];
			}

			/************************************************************************
			 * strings, members
			 */

			static bool sameAlias(const char* _a, TsubStringRef& _b){
				int n = _b.length();
				return (strlen(_a) == static_cast<size_t>(n)) && (memcmp(_a,_b.c_str(),n) == 0);
			}

			Tmember* findMember(TsubStringRef& _alias){
				for (auto& m : Fmembers)
					if (m.used && sameAlias(m.alias,_alias)) return &m;
				return nullptr;
			}

			Tmember* findMember(const char* _alias){
				TsubStringRef a(_alias,_alias+strlen(_alias));
				return findMember(a);
			}

			Tmember* findMemberByAddr(const Taddr& _addr){
				for (auto& m : Fmembers)
					if (m.used && m.addr == _addr) return &m;
				return nullptr;
			}

			Tmember* addMember(TsubStringRef& _alias, const Taddr& _addr, Tcs _cs){
				if (_alias.length() < 1 || _alias.length() > ALIAS_LEN) return nullptr;
				for (auto& m : Fmembers){
					if (m.used) continue;
					m.used = true;
					memcpy(m.alias,_alias.c_str(),_alias.length());
					m.alias[_alias.length()] = '\0';
					m.addr = _addr;
					m.treeCS = _cs;
					m.lastSeen = now();
					m.typeOwner = nullptr;
#if SDDS_DYNAMIC_TREE
					if (Froot){
						m.mirror = sdds::dyn::createStruct(m.alias,strlen(m.alias));
						if (m.mirror){
							m.mirror->setLoadState(sdds::dyn::TdynStruct::LoadState::unloaded);
							m.mirror->setValuesPending(true);
							//appended: no index of the other members shifts, so it must not change
							//the treeCS of a server offering the mirror (all its clients would
							//relink); children added to a struct that is loading do not count
							auto st = Froot->loadState();
							Froot->setLoadState(sdds::dyn::TdynStruct::LoadState::loading);
							Froot->addDescr(m.mirror);
							Froot->setLoadState(st);
						}
					}
#endif
					return &m;
				}
				return nullptr;
			}

			/** bindings of a member start again (also after typeMismatch/pathInvalid) */
			void restartBindings(Tmember& _m){
				for (auto b = Fbindings; b; b = b->FnextBinding){
					if (!b->Fconn && strcmp(b->alias(),_m.alias) == 0)
						b->state = TvbusBindingState::e::idle;
				}
			}

			/**
			 * everything of a member starts again: connections dropped locally (the
			 * server cleans up after its port timeout or has restarted), mirror emptied
			 * (removing), its first level loaded again if it was loaded
			 */
			void resetMember(Tmember& _m){
				for (auto& c : Fconns)
					if (c.state != Cstate::free && c.member == &_m) freeConn(c);
				_m.typeOwner = nullptr;
#if SDDS_DYNAMIC_TREE
				if (_m.mirror){
					bool wasLoaded = _m.mirror->loadState() != sdds::dyn::TdynStruct::LoadState::unloaded;
					Fresetting = true;
					while (Tdescr* d = _m.mirror->firstChild())
						sdds::dyn::destroy(d);
					Fresetting = false;
					_m.enums.clear();
					_m.mirror->setLoadState(sdds::dyn::TdynStruct::LoadState::unloaded);
					_m.mirror->setValuesPending(true);
					if (wasLoaded) requestLoad(_m.mirror);
				}
#endif
				restartBindings(_m);
			}

			void removeMember(Tmember& _m){
				for (auto& c : Fconns)
					if (c.state != Cstate::free && c.member == &_m) freeConn(c);
#if SDDS_DYNAMIC_TREE
				if (_m.mirror){
					Fresetting = true;
					sdds::dyn::destroy(_m.mirror);
					Fresetting = false;
					_m.mirror = nullptr;
				}
				_m.enums.clear();
#endif
				restartBindings(_m);
				_m.used = false;
			}

			/************************************************************************
			 * connections
			 */

			void initConn(Tconn& c, Tmember* _m, Tdescr* _target, Role _role){
				c.member = _m;
				c.target = _target;
				c.binding = nullptr;
				c.role = _role;
				c.state = Cstate::idle;
				c.await = false;
				c.backoff = false;
				c.pathKnown = false;
				c.wantTypes = false;
				c.typesDone = false;
				c.kaPending = false;
				c.lingering = false;
				c.objLinked = false;
				c.serverPort = 0;
				c.retry = Ttiming::RETRY_FIRST;
				c.closeTries = 0;
				c.lastRx = c.lastTx = now();
				c.pathLen = 0;
				c.wantOn = false;
				c.linkTime = NO_LINK;
				c.wrFirst = 1; c.wrLast = 0;
				c.msgCnt = 0;
				resetTypes(c);
			}

			Tconn* allocConn(Tmember* _m, Tdescr* _target, Role _role){
				for (auto& c : Fconns){
					if (c.state != Cstate::free) continue;
					initConn(c,_m,_target,_role);
					return &c;
				}
				return nullptr;
			}

			void resetTypes(Tconn& _c){
				memset(_c.received,0,sizeof(_c.received));
				_c.typeLast = -1;
				_c.reqToEnd = false;
				_c.typeRx = 0;
				_c.enumActive = false;
#if SDDS_DYNAMIC_TREE
				dropSlots(_c);
				_c.ahead.free();
#endif
			}

#if SDDS_DYNAMIC_TREE
			void dropSlots(Tconn& _c){
				if (!_c.slots) return;
				for (int i = 0; i<MAX_ITEMS; i++)
					if (_c.slots[i]) sdds::dyn::destroy(_c.slots[i]);
				sdds::dyn::release(_c.slots);
				_c.slots = nullptr;
				_c.buf.free();
				_c.name.free();
			}
#endif

			TobjectEventList* targetEvents(Tconn& _c){
				if (!_c.target) return nullptr;
				if (_c.target->isStruct()) return _c.menuHandle()->events();
				return static_cast<TarrayBase*>(_c.target)->events();
			}

			void unlinkObj(Tconn& _c){
				if (!_c.objLinked) return;
				auto evs = targetEvents(_c);
				if (evs) evs->remove_quiet(&_c.obj);
				_c.objLinked = false;
			}

			void linkObj(Tconn& _c){
				if (_c.objLinked || !_c.target) return;
				_c.obj.setObservedObj(_c.target);
				_c.obj.setObservedRange(0,sdds::TrangeItem_max);
				auto evs = targetEvents(_c);
				if (!evs) return;
				evs->push_first_quiet(&_c.obj);
				_c.objLinked = true;
			}

			/** release a connection locally (no message) */
			void freeConn(Tconn& _c){
				if (_c.state == Cstate::free) return;
				_c.ev.reclaim();
				_c.obj.event()->reclaim();
				_c.obj.afterDispatch();		//no changed range left
				unlinkObj(_c);
				Tmember* m = _c.member;
				if (m && m->typeOwner == &_c){
					m->typeOwner = nullptr;
					wakeTypeWaiters(*m);
				}
#if SDDS_DYNAMIC_TREE
				//a level being loaded stays unloaded
				if (_c.role != Role::binding && !_c.binding && _c.target && _c.target->isStruct() && _c.wantTypes && !_c.typesDone){
					auto s = static_cast<sdds::dyn::TdynStruct*>(_c.menuHandle());
					if (s->loadState() == sdds::dyn::TdynStruct::LoadState::loading)
						s->setLoadState(sdds::dyn::TdynStruct::LoadState::unloaded);
				}
#endif
				resetTypes(_c);
				if (_c.binding && _c.binding->Fconn == &_c){
					_c.binding->Fconn = nullptr;
					if (_c.binding->state == TvbusBindingState::e::active || _c.binding->state == TvbusBindingState::e::connecting)
						_c.binding->state = TvbusBindingState::e::idle;
				}
				_c.binding = nullptr;
				_c.member = nullptr;
				_c.target = nullptr;
				_c.state = Cstate::free;
			}

			/** go on with the next step (not while waiting for an answer or a back off) */
			void kick(Tconn& _c){
				if (_c.state == Cstate::free || _c.await || _c.backoff) return;
				_c.ev.setTimeEvent(0);
			}

			void wakeTypeWaiters(Tmember& _m){
				for (auto& c : Fconns)
					if (c.state != Cstate::free && c.member == &_m && c.wantTypes && !c.typesDone)
						kick(c);
			}

			/**
			 * values of a struct of the mirror current or not (a server holds back the
			 * first answer to a link request while they are not: TmenuHandle::valuesPending)
			 */
			void setValuesPending(Tconn& _c, bool _pending){
#if SDDS_DYNAMIC_TREE
				//only structs of the mirror (a stopped binding has no binding pointer any more, but its role)
				if (_c.role == Role::binding || _c.binding || !_c.target || !_c.target->isStruct()) return;
				static_cast<sdds::dyn::TdynStruct*>(_c.menuHandle())->setValuesPending(_pending);
#else
				(void)_c; (void)_pending;
#endif
			}

			/** something went wrong: same connection again after the back off */
			void fail(Tconn& _c){
				_c.await = false;
				Tmember* m = _c.member;
				if (m && m->typeOwner == &_c){
					m->typeOwner = nullptr;
					wakeTypeWaiters(*m);
				}
				if (_c.state == Cstate::active || _c.state == Cstate::link){
					_c.linkTime = NO_LINK;
					setValuesPending(_c,true);
				}
				_c.state = Cstate::idle;
				_c.backoff = true;
				_c.ev.setTimeEvent(_c.retry);
				_c.retry = static_cast<dtypes::uint16>(_c.retry*2 > Ttiming::RETRY_MAX ? Ttiming::RETRY_MAX : _c.retry*2);
			}

			/** the server forgot the port (or will): open again */
			void lostPort(Tconn& _c){
				_c.serverPort = 0;
				_c.linkTime = NO_LINK;
				fail(_c);
			}

			void startRequest(Tconn& _c, Cstate _s, int _timeout){
				_c.state = _s;
				_c.await = true;
				_c.lastTx = now();
				_c.ev.setTimeEvent(_timeout);
			}

			void writePath(TprotStream& _ps, Tconn& _c, TpathEntry _first, TpathEntry _n){
				_ps.writeVal(static_cast<TpathLength>(_c.pathLen + 2));
				for (int i = 0; i<_c.pathLen; i++) _ps.writePathEntry(_c.path[i]);
				_ps.writePathEntry(_first);
				_ps.writePathEntry(_n);
			}

			/************************************************************************
			 * requests
			 */

			void sendDns(Tconn& _c, TprotStream& _ps){
				_ps.setHeader(_c.member->addr,0,TvbusProtocoll::dns_req);
				_ps.writePort(portOf(_c));
				_ps.writeVal(static_cast<TpathLength>(2));
				_ps.writePathEntry(0);
				_ps.writePathEntry(PATH_ALL);
				_ps.writeString(_c.binding->path(),false);
				_ps.setSendPending();
				startRequest(_c,Cstate::dns,Ttiming::REPLY_TIMEOUT);
			}

			void sendOpen(Tconn& _c, TprotStream& _ps){
				_ps.setHeader(_c.member->addr,0,TvbusProtocoll::port_open);
				_ps.writePort(portOf(_c));
				_ps.setSendPending();
				startRequest(_c,Cstate::open,Ttiming::REPLY_TIMEOUT);
			}

			void sendClose(Tconn& _c, TprotStream& _ps){
				setValuesPending(_c,true);
				_ps.setHeader(_c.member->addr,_c.serverPort,TvbusProtocoll::port_close);
				_ps.writePort(portOf(_c));
				_ps.setSendPending();
				startRequest(_c,Cstate::close,Ttiming::CLOSE_RETRY);
			}

			void sendKa(Tconn& _c, TprotStream& _ps){
				_c.kaPending = false;
				_ps.setHeader(_c.member->addr,_c.serverPort,TvbusProtocoll::port_ka);
				_ps.writePort(portOf(_c));
				_ps.setSendPending();
				_c.lastTx = now();
			}

			/** type request for the first gap: everything at first, later the missing entries */
			void sendTypeReq(Tconn& _c, TprotStream& _ps){
				int first = 0;
				while (first < MAX_ITEMS && _c.isReceived(first)) first++;
				if (first >= MAX_ITEMS) return typeError(_c);
				bool receivedBehind = false;
				int end = first;		//first received entry behind the gap
				while (end < MAX_ITEMS && !_c.isReceived(end)) end++;
				receivedBehind = end < MAX_ITEMS;
				TpathEntry n;
				if (_c.typeLast >= 0){
					int last = end-1 < _c.typeLast ? end-1 : _c.typeLast;
					n = static_cast<TpathEntry>(last - first + 1);
					_c.reqToEnd = false;
				}
				else if (receivedBehind){
					n = static_cast<TpathEntry>(end - first);
					_c.reqToEnd = false;
				}
				else{
					n = PATH_ALL;
					_c.reqToEnd = true;
				}
				_c.reqFirst = static_cast<dtypes::uint16>(first);
				_c.enumActive = false;
				_c.typeRx = 0;

				if (TprotStream::Tvariant::TYPE_REQ_ON_PORT)
					_ps.setHeader(_c.member->addr,_c.serverPort,TvbusProtocoll::ds_type_req);
				else
					_ps.setHeader(_c.member->addr,0,TvbusProtocoll::ds_type_req);
				_ps.writePort(portOf(_c));
				writePath(_ps,_c,static_cast<TpathEntry>(first),n);
				_ps.setSendPending();
				startRequest(_c,Cstate::type,Ttiming::TYPE_TIMEOUT);
			}

			void sendLinkReq(Tconn& _c, TprotStream& _ps){
				_ps.setHeader(_c.member->addr,_c.serverPort,TvbusProtocoll::ds_link_req);
				TpathEntry n = (_c.wantLast >= sdds::TrangeItem_max) ? PATH_ALL : static_cast<TpathEntry>(_c.wantLast - _c.wantFirst + 1);
				if (_c.role == Role::string)
					writePath(_ps,_c,0,PATH_ALL);
				else
					writePath(_ps,_c,_c.wantFirst,n);
				_ps.writeVal(_c.wantTime);
				_ps.setSendPending();
				_c.linkFirst = _c.wantFirst;
				_c.linkLast = _c.wantLast;
				_c.linkTime = _c.wantTime;
				linkObj(_c);
				startRequest(_c,Cstate::link,Ttiming::REPLY_TIMEOUT);
			}

			/************************************************************************
			 * values
			 */

			/** own observers of the target out of the way while values of the other side are written */
			void suspendOwn(Tdescr* _target, bool _suspend){
				for (auto& c : Fconns){
					if (c.state == Cstate::free || !c.objLinked || c.target != _target) continue;
					auto evs = targetEvents(c);
					if (_suspend) evs->remove_quiet(&c.obj);
					else evs->push_first_quiet(&c.obj);
				}
			}

			/** may this entry be written to the other side by this connection */
			bool writable(Tconn& _c, Tdescr* _d){
				if (_d->typeId() >= sdds::typeIds::first_compose_type) return false;
				if (_d->option().readonly()) return false;
				if (_c.role == Role::main) return !_d->option().limitUpdate();
				if (_c.role == Role::timed) return _d->option().limitUpdate();
				return true;
			}

			/** one ds_link message with local changes; the rest in the next run */
			bool sendWrite(Tconn& _c, TprotStream& _ps){
				TmenuHandle* mh = _c.menuHandle();
				int i = _c.wrFirst;
				Tdescr* d = mh->get(i);
				while (d && i <= _c.wrLast && !writable(_c,d)){ d = d->next(); i++; }
				if (!d || i > _c.wrLast){
					_c.wrFirst = 1; _c.wrLast = 0;
					return false;
				}
				_ps.setHeader(_c.member->addr,_c.serverPort,TvbusProtocoll::ds_link);
				_ps.writeMsgCnt(static_cast<TmsgCnt>(TvbusProtocoll::fLAST_MSG | (_c.msgCnt++ & 0x7F)));
				_ps.writeVal(static_cast<TpathEntry>(i));
				while (d && i <= _c.wrLast && writable(_c,d)){
					if (!values::write(_ps,d)) break;
					d = d->next();
					i++;
				}
				_c.wrFirst = static_cast<dtypes::uint16>(i);
				if (!d || _c.wrFirst > _c.wrLast){ _c.wrFirst = 1; _c.wrLast = 0; }
				_ps.setSendPending();
				_c.lastTx = now();
				return true;
			}

#if SDDS_DYNAMIC_TREE
			/**
			 * a string written locally: over its link in pieces, the format the server
			 * uses for its data (array flag, msgCnt, firstIdx, arraySize; at firstIdx 0
			 * the length byte, then the characters); LAST with the last piece. wrFirst is
			 * the next index (0 = from the start), wrLast 0xFFFF while a write is pending.
			 */
			bool sendStringPiece(Tconn& _c, TprotStream& _ps){
				auto str = static_cast<TstringBase*>(_c.target);
				int len = str->length();
				int idx = _c.wrFirst;
				if (str->option().readonly() || len > 255 || idx > len){
					_c.wrFirst = 1; _c.wrLast = 0;
					return false;
				}
				_ps.setHeader(_c.member->addr,_c.serverPort,TvbusProtocoll::ds_link);
				_ps.ctrl(TvbusProtocoll::ctrl_arrayFlag);
				_ps.writeMsgCnt(static_cast<TmsgCnt>(_c.msgCnt++ & 0x7F));
				_ps.writeVal(static_cast<TpathEntry>(idx));
				_ps.writePathEntry(static_cast<TpathEntry>(len+1));
				int chr = 0;
				if (idx == 0){
					_ps.writeByte(static_cast<dtypes::uint8>(len));
					idx = 1;
				}
				else chr = idx - 1;
				int n = len - chr;
				if (n > _ps.spaceAvailableForWrite()) n = _ps.spaceAvailableForWrite();
				if (n > 0) _ps.writeBytesNoCheck(str->c_str() + chr,n);
				if (chr + n >= len){
					_ps.msgCnt(static_cast<TmsgCnt>(_ps.msgCnt() | TvbusProtocoll::fLAST_MSG));
					_c.wrFirst = 1; _c.wrLast = 0;
				}
				else
					_c.wrFirst = static_cast<dtypes::uint16>(idx + n);
				_ps.setSendPending();
				_c.lastTx = now();
				return true;
			}
#endif

			/************************************************************************
			 * answers
			 */

			void onData(Tconn& _c, TprotStream& _ps){
				if (_c.state != Cstate::link && _c.state != Cstate::active) return;
				TmsgCnt msgCnt = 0;
				TpathEntry first = 0;
				if (!_ps.readVal(msgCnt) || !_ps.readVal(first)) return;
				if (_c.state == Cstate::link){
					//no ack for a link request: linked with the first data
					_c.state = Cstate::active;
					setValuesPending(_c,false);		//the values of the other side are there now
					_c.await = false;
					_c.ev.reclaim();
					_c.retry = Ttiming::RETRY_FIRST;
					if (_c.binding) _c.binding->state = TvbusBindingState::e::active;
					kick(_c);		//local changes in the meantime
				}

				if (_c.role == Role::string){
#if SDDS_DYNAMIC_TREE
					onStringData(_c,_ps,first,(msgCnt & TvbusProtocoll::fLAST_MSG) != 0);
#endif
					return;
				}

				TmenuHandle* mh = _c.menuHandle();
				Tdescr* d = mh->get(first);
				int n = 0;
				suspendOwn(_c.target,true);
				while (d && _ps.bytesAvailableForRead() > 0){
					if (!values::read<false>(_ps,d)) break;		//readonly too: values of the other side
					d->callbacks()->notify();
					n++;
					d = d->next();
				}
				mh->events()->signal(static_cast<sdds::TrangeItem>(first),n);
				suspendOwn(_c.target,false);
			}

#if SDDS_DYNAMIC_TREE
			void onStringData(Tconn& _c, TprotStream& _ps, TpathEntry _first, bool _last){
				TpathEntry arraySize = 0;
				if (!_ps.readVal(arraySize)) return;
				if (_first == 0){
					_c.buf.clear();
					if (!_ps.readOfs(1)) return;		//length of the string
				}
				else if (_first != _c.buf.size() + 1){
					_c.buf.clear();
					return;		//a piece is missing: wait for the next change
				}
				while (_ps.bytesAvailableForRead() > 0){
					dtypes::uint8 ch = 0;
					_ps.readVal(ch);
					_c.buf.push(static_cast<char>(ch));
				}
				if (!_last) return;
				auto str = static_cast<TstringBase*>(_c.target);
				TsubStringRef s(_c.buf.size() ? _c.buf.data() : "",(_c.buf.size() ? _c.buf.data() : "") + _c.buf.size());
				suspendOwn(_c.target,true);
				str->setValue(s);
				suspendOwn(_c.target,false);
				_c.buf.clear();
			}
#endif

			void onOpenAnswer(Tconn& _c, TprotStream& _ps){
				if (_c.state != Cstate::open || !_c.await) return;
				Tport sp = 0;
				if (!_ps.readVal(sp)) return;
				_c.serverPort = sp;
				_c.await = false;
				_c.ev.reclaim();
				_c.state = Cstate::idle;
				_c.linkTime = NO_LINK;
				kick(_c);
			}

			void onCloseAnswer(Tconn& _c){
				if (_c.state != Cstate::close) return;
				_c.serverPort = 0;
				_c.await = false;
				_c.ev.reclaim();
				_c.state = Cstate::idle;
				_c.linkTime = NO_LINK;
				kick(_c);
			}

			void onDnsAnswer(Tconn& _c, TprotStream& _ps){
				if (_c.state != Cstate::dns || !_c.await) return;
				TpathLength len = 0;
				if (!_ps.readVal(len) || len < 2 || len - 2 > MAX_DEPTH) return pathInvalid(_c);
				for (int i = 0; i<len; i++){
					TpathEntry e = 0;
					if (!_ps.readVal(e)) return pathInvalid(_c);
					if (i < len-2) _c.path[i] = e;
					else if (i == len-2 && e != 0) return pathInvalid(_c);
					else if (i == len-1 && e != PATH_ALL) return pathInvalid(_c);	//a variable, not a struct
				}
				_c.pathLen = static_cast<dtypes::uint8>(len - 2);
				_c.pathKnown = true;
				_c.await = false;
				_c.ev.reclaim();
				_c.state = Cstate::idle;
				kick(_c);
			}

			/** the connection is not wanted any more: close the server port (if any), then free */
			void stopConn(Tconn& _c){
				_c.await = false;
				_c.backoff = false;
				_c.ev.reclaim();
				Tmember* m = _c.member;
				if (m && m->typeOwner == &_c){
					m->typeOwner = nullptr;
					wakeTypeWaiters(*m);
				}
				resetTypes(_c);
				_c.wantTypes = false;
				_c.wantOn = false;
				_c.state = Cstate::idle;
				kick(_c);
			}

			/** a binding stops until its member restarts or changes its tree */
			void stopBinding(Tconn& _c, TvbusBindingState::e _state){
				auto b = _c.binding;
				if (b){
					b->Fconn = nullptr;
					b->state = _state;
				}
				_c.binding = nullptr;
				stopConn(_c);
			}

			void pathInvalid(Tconn& _c){
				if (_c.binding) return stopBinding(_c,TvbusBindingState::e::pathInvalid);
				//the tree of the member is not what the mirror thinks
				if (_c.member) resetMember(*_c.member);
			}

			void typeMismatch(Tconn& _c){
				stopBinding(_c,TvbusBindingState::e::typeMismatch);
			}

			void typeError(Tconn& _c){
				if (_c.binding) return typeMismatch(_c);
#if SDDS_DYNAMIC_TREE
				//unknown type in the mirror: the level stays unloaded
				if (_c.target && _c.target->isStruct()){
					auto s = static_cast<sdds::dyn::TdynStruct*>(_c.menuHandle());
					if (s->loadState() == sdds::dyn::TdynStruct::LoadState::loading)
						s->setLoadState(sdds::dyn::TdynStruct::LoadState::unloaded);
				}
#endif
				stopConn(_c);
			}

			void onError(Tconn& _c, TprotStream& _ps){
				dtypes::uint8 err = 0;
				if (!_ps.readVal(err)) return;
				if (_c.state == Cstate::free || _c.state == Cstate::idle || _c.state == Cstate::active) {
					if (err == TvbusProtocoll::err_invalidPort) lostPort(_c);
					return;
				}
				switch (err){
					case TvbusProtocoll::err_invalidPort:
						return lostPort(_c);
					case TvbusProtocoll::err_invalidPath:
						if (_c.state == Cstate::type && _c.reqToEnd){
							//asked for everything from reqFirst on: there is nothing there
							_c.typeLast = static_cast<dtypes::int16>(_c.reqFirst - 1);
							_c.await = false;
							_c.ev.reclaim();
							_c.state = Cstate::idle;
							if (allReceived(_c)) return typesComplete(_c);
							return fail(_c);
						}
						return pathInvalid(_c);
					case TvbusProtocoll::err_serverBusy:
					case TvbusProtocoll::err_loading:		//a mirror on the other side loads the struct
					case TvbusProtocoll::err_noMorePorts:
					default:
						return fail(_c);
				}
			}

			bool allReceived(Tconn& _c){
				for (int i = 0; i<=_c.typeLast; i++)
					if (!_c.isReceived(i)) return false;
				return _c.typeLast >= 0 || _c.reqToEnd;
			}

			/** a type entry of a binding compared with the local struct */
			bool compareEntry(Tconn& _c, int _idx, dtypes::uint8 _type, dtypes::uint8 _opt, TsubStringRef& _name, bool _isEnum){
				Tdescr* d = _c.menuHandle()->get(_idx);
				if (!d) return false;
				const char* n = d->name();
				if (!n || strlen(n) != static_cast<size_t>(_name.length()) || memcmp(n,_name.c_str(),_name.length()) != 0) return false;
				auto local = d->typeId();
				if (_isEnum) return local == static_cast<dtypes::uint8>(sdds::Ttype::ENUM);
				if (_type == static_cast<dtypes::uint8>(sdds::Ttype::STRUCT) && (_opt & sdds::Toption::FIELD) == sdds::opt::showString.raw())
					return local == static_cast<dtypes::uint8>(sdds::Ttype::STRING);
				return local == _type;
			}

#if SDDS_DYNAMIC_TREE
			/** a type entry of the mirror: node created, attached when the level is complete */
			bool createEntry(Tconn& _c, int _idx, dtypes::uint8 _type, dtypes::uint8 _opt, TsubStringRef& _name){
				if (!_c.slots){
					_c.slots = static_cast<Tdescr**>(sdds::dyn::allocate(sizeof(Tdescr*)*MAX_ITEMS));
					if (!_c.slots) return false;
					memset(_c.slots,0,sizeof(Tdescr*)*MAX_ITEMS);
				}
				Tdescr* d;
				auto opt = sdds::Toption(_opt);
				if (_type == static_cast<dtypes::uint8>(sdds::Ttype::STRUCT)){
					if ((_opt & sdds::Toption::FIELD) == sdds::opt::showString.raw())
						d = sdds::dyn::create(static_cast<dtypes::uint8>(sdds::Ttype::STRING),opt,_name.c_str(),_name.length());
					else{
						auto s = sdds::dyn::createStruct(_name.c_str(),_name.length(),opt);
						if (s){
							s->setLoadState(sdds::dyn::TdynStruct::LoadState::unloaded);
							s->setValuesPending(true);
						}
						d = s;
					}
				}
				else
					d = sdds::dyn::create(_type,opt,_name.c_str(),_name.length());
				if (!d) return false;
				_c.slots[_idx] = d;
				return true;
			}
#endif

			/**
			 * a piece of an enum: whole (UDP) or in pieces (bus, index > 0); the texts
			 * come with a length byte instead of '\0'
			 * @return 1 complete, 0 not yet, -1 error
			 */
			int enumPiece(Tconn& _c, int _idx, dtypes::uint8 _opt, TsubStringRef& _name, TprotStream& _ps){
				dtypes::uint8 typeExt = 0, bufSize = 0, index = 0;
				if (!_ps.readVal(typeExt) || !_ps.readVal(bufSize) || !_ps.readVal(index)) return 0;
				const char* local = nullptr;
				if (_c.binding){
					Tdescr* d = _c.menuHandle()->get(_idx);
					if (!d || d->type() != sdds::Ttype::ENUM) return -1;
					auto info = static_cast<TenumBase*>(d)->enumInfo();
					if (info.bufferSize - 1 != bufSize) return -1;
					local = info.buffer;
				}
				if (index == 0){
					if (_c.binding && !compareEntry(_c,_idx,0,_opt,_name,true)) return -1;
					_c.enumActive = true;
					_c.enumIdx = static_cast<dtypes::uint16>(_idx);
					_c.enumPos = 0;
					_c.enumSep = 0;
					_c.enumSize = bufSize;
					_c.enumOpt = _opt;
#if SDDS_DYNAMIC_TREE
					if (!_c.binding){
						_c.buf.clear();		//the first length byte becomes the leading '\0'
						_c.name.clear();
						for (int i = 0; i<_name.length(); i++) _c.name.push(_name.c_str()[i]);
					}
#endif
				}
				else if (!_c.enumActive || _c.enumIdx != _idx || _c.enumPos != index){
					_c.enumActive = false;		//a piece is missing: the entry is asked for again
					return 0;
				}
				while (_c.enumPos < _c.enumSize && _ps.bytesAvailableForRead() > 0){
					dtypes::uint8 b = 0;
					_ps.readVal(b);
					char ch;
					if (_c.enumPos == _c.enumSep){
						ch = '\0';
						_c.enumSep = static_cast<dtypes::uint16>(_c.enumPos + 1 + b);
					}
					else
						ch = static_cast<char>(b);
					if (local){
						char l = local[_c.enumPos];
						dtypes::uint8 exp = (l == '\0') ? static_cast<dtypes::uint8>(strlen(local + _c.enumPos + 1)) : static_cast<dtypes::uint8>(l);
						if (exp != b) return -1;
					}
#if SDDS_DYNAMIC_TREE
					else if (!_c.buf.push(ch)) return -1;
#endif
					(void)ch;
					_c.enumPos++;
				}
				if (_c.enumPos < _c.enumSize) return 0;
				_c.enumActive = false;
#if SDDS_DYNAMIC_TREE
				if (!_c.binding){
					if (!_c.buf.push('\0') || !_c.buf.push('\0')) return -1;
					auto table = _c.member->enums.add(_c.buf.data(),_c.buf.size(),-1);
					if (!table) return -1;
					if (!_c.slots){
						_c.slots = static_cast<Tdescr**>(sdds::dyn::allocate(sizeof(Tdescr*)*MAX_ITEMS));
						if (!_c.slots) return -1;
						memset(_c.slots,0,sizeof(Tdescr*)*MAX_ITEMS);
					}
					Tdescr* d = sdds::dyn::create(static_cast<dtypes::uint8>(sdds::Ttype::ENUM),sdds::Toption(_c.enumOpt),
						_c.name.size() ? _c.name.data() : "",_c.name.size(),table);
					if (!d) return -1;
					_c.slots[_idx] = d;
					_c.buf.free();
					_c.name.free();
				}
#endif
				return 1;
			}

			void onType(Tconn& _c, TprotStream& _ps){
				if (_c.state != Cstate::type || !_c.await) return;
				TmsgCnt msgCnt = 0;
				TpathEntry idx = 0;
				dtypes::uint8 type = 0, opt = 0;
				if (!_ps.readVal(msgCnt) || !_ps.readVal(idx) || !_ps.readVal(type) || !_ps.readVal(opt)) return;
				auto name = _ps.readString();
				bool last = (msgCnt & TvbusProtocoll::fLAST_MSG) != 0;
				_c.typeRx++;
				_c.ev.setTimeEvent(Ttiming::TYPE_TIMEOUT);
				if (idx >= MAX_ITEMS) return typeError(_c);

				if (!_c.isReceived(idx)){
					int res;
					bool isEnum = (type == static_cast<dtypes::uint8>(sdds::Ttype::UINT8)) && (_ps.bytesAvailableForRead() > 0);
					if (isEnum)
						res = enumPiece(_c,idx,opt,name,_ps);
					else if (_c.binding)
						res = compareEntry(_c,idx,type,opt,name,false) ? 1 : -1;
					else{
#if SDDS_DYNAMIC_TREE
						res = createEntry(_c,idx,type,opt,name) ? 1 : -1;
#else
						res = -1;
#endif
					}
					if (res < 0) return typeError(_c);
					if (res > 0) _c.setReceived(idx);
				}

				if (!last) return;
				if (_c.reqToEnd) _c.typeLast = static_cast<dtypes::int16>(idx);
				_c.await = false;
				_c.ev.reclaim();
				_c.state = Cstate::idle;
				if (allReceived(_c)) return typesComplete(_c);
				kick(_c);		//ask for the gaps
			}

			void typesComplete(Tconn& _c){
				Tmember* m = _c.member;
				if (m->typeOwner == &_c){
					m->typeOwner = nullptr;
					wakeTypeWaiters(*m);
				}
				int count = _c.typeLast + 1;
				_c.typesDone = true;
				_c.retry = Ttiming::RETRY_FIRST;
				if (_c.binding){
					if (count != _c.menuHandle()->childCount()) return typeMismatch(_c);
					_c.wantOn = true;
					_c.wantFirst = 0;
					_c.wantLast = sdds::TrangeItem_max;
					_c.wantTime = _c.binding->linkTime();
					kick(_c);
					return;
				}
#if SDDS_DYNAMIC_TREE
				auto s = static_cast<sdds::dyn::TdynStruct*>(_c.menuHandle());
				for (int i = 0; i<count; i++){
					Tdescr* d = _c.slots ? _c.slots[i] : nullptr;
					if (!d) continue;
					_c.slots[i] = nullptr;
					s->addDescr(d);
				}
				dropSlots(_c);
				s->setLoadState(sdds::dyn::TdynStruct::LoadState::loaded);
				updateLinks(s);
				kick(_c);
				if (_c.ahead.size()){
					//go on along the wanted path (may take over this connection: nothing of _c after this)
					char rest[256];
					int len = _c.ahead.size();
					memcpy(rest,_c.ahead.data(),len);
					_c.ahead.free();
					wantPath(s,rest,len);
				}
#endif
			}

			/************************************************************************
			 * steps of a connection
			 */

			void step(Tconn& _c, TprotStream& _ps){
				if (!_c.member){ freeConn(_c); return; }

				if (_c.binding && !_c.pathKnown){
					if (_c.binding->path()[0] == '\0'){
						_c.pathLen = 0;
						_c.pathKnown = true;
					}
					else
						return sendDns(_c,_ps);
				}

				if (_c.wantTypes && !_c.typesDone){
					_c.lingering = false;
					if (TprotStream::Tvariant::TYPE_REQ_ON_PORT){
						if (!_c.serverPort) return sendOpen(_c,_ps);
					}
					else{
						Tmember* m = _c.member;
						if (m->typeOwner && m->typeOwner != &_c) return;		//woken when it is free
						m->typeOwner = &_c;
					}
					return sendTypeReq(_c,_ps);
				}

				if (_c.wantOn){
					_c.lingering = false;
					if (!_c.serverPort) return sendOpen(_c,_ps);
					if (_c.state != Cstate::active || _c.linkFirst != _c.wantFirst || _c.linkLast != _c.wantLast || _c.linkTime != _c.wantTime)
						return sendLinkReq(_c,_ps);
					if (_c.hasWrite()){
						bool sent;
#if SDDS_DYNAMIC_TREE
						if (_c.role == Role::string) sent = sendStringPiece(_c,_ps);
						else
#endif
						sent = sendWrite(_c,_ps);
						if (sent){
							if (_c.hasWrite()) _c.ev.setTimeEvent(0);
							return;
						}
					}
					if (_c.kaPending) return sendKa(_c,_ps);
					return;
				}

				if (_c.serverPort){
					//not needed any more: a link is closed at once (it keeps the server
					//sending), a port without one (types loaded) stays open for a while
					if (_c.linkTime == NO_LINK && !_c.lingering){
						_c.lingering = true;
						_c.lingerStart = now();
					}
					auto left = Ttiming::PORT_LINGER - static_cast<int>(static_cast<dtypes::TtickCount_signed>(now() - _c.lingerStart));
					if (_c.linkTime == NO_LINK && left > 0){
						_c.ev.setTimeEvent(left);
						return;
					}
					_c.lingering = false;
					unlinkObj(_c);
					_c.state = Cstate::close;
					return sendClose(_c,_ps);
				}
				freeConn(_c);
			}

			void onTimeout(Tconn& _c, TprotStream& _ps){
				_c.await = false;
				switch (_c.state){
					case Cstate::type:
						if (_c.typeRx > 0){
							//answers came, the last one(s) got lost: ask for the gaps
							_c.state = Cstate::idle;
							return step(_c,_ps);
						}
						return fail(_c);
					case Cstate::close:
						if (++_c.closeTries < Ttiming::CLOSE_TRIES)
							return sendClose(_c,_ps);
						_c.serverPort = 0;
						_c.state = Cstate::idle;
						return step(_c,_ps);
					case Cstate::link:
						//no data: maybe the server forgot the port
						return lostPort(_c);
					default:
						return fail(_c);
				}
			}

			/************************************************************************
			 * housekeeping
			 */

			void tick(TprotStream& _ps){
#if SDDS_DYNAMIC_TREE
				if (Froot && Froot->childrenPending() && elapsed(Fstart,Ttiming::MEMBER_SETTLE))
					Froot->setLoadState(sdds::dyn::TdynStruct::LoadState::loaded);		//members known
#endif
				for (auto& m : Fmembers)
					if (m.used && elapsed(m.lastSeen,Ttiming::MEMBER_TIMEOUT)) removeMember(m);

				for (auto& c : Fconns){
					if (c.state != Cstate::active || !c.serverPort) continue;
					if (elapsed(c.lastRx,Ttiming::PORT_TIMEOUT)){
						c.lastRx = now();
						lostPort(c);
					}
					else if (elapsed(c.lastTx,Ttiming::PORT_KEEPALIVE)){
						c.kaPending = true;
						kick(c);
					}
				}

				bool sent = false;
				for (auto b = Fbindings; b; b = b->FnextBinding){
					if (b->Fconn) continue;
					if (b->state == TvbusBindingState::e::typeMismatch || b->state == TvbusBindingState::e::pathInvalid) continue;
					Tmember* m = findMember(b->alias());
					if (m){
						Tconn* c = allocConn(m,b->local(),Role::binding);
						if (!c) continue;
						c->binding = b;
						c->wantTypes = true;
						b->Fconn = c;
						b->state = TvbusBindingState::e::connecting;
						kick(*c);
						continue;
					}
					b->state = TvbusBindingState::e::searching;
					if (sent || !elapsed(b->FnextWhoIs,0)) continue;
					_ps.setHeader(TprotStream::ADDR_BROADCAST(),0,TvbusProtocoll::dhcp_whoIsReq);
					_ps.writeString(b->alias());
					_ps.setSendPending();
					b->FnextWhoIs = now() + Ttiming::WHOIS_TIME;
					sent = true;
				}
				Ftick.setTimeEvent(Ttiming::TICK);
			}

#if SDDS_DYNAMIC_TREE
			/************************************************************************
			 * mirror: loading, observers, links
			 */

			Tmember* memberOf(Tdescr* _node){
				if (!Froot) return nullptr;
				Tdescr* d = _node;
				while (d && d->parent() != Froot) d = d->parent();
				if (!d) return nullptr;
				for (auto& m : Fmembers)
					if (m.used && m.mirror == d) return &m;
				return nullptr;
			}

			/** path of a struct (or string) of the mirror below its member */
			bool pathOf(Tdescr* _node, Tmember& _m, Tconn& _c){
				TpathEntry rev[MAX_DEPTH+1];
				int n = 0;
				Tdescr* d = _node;
				while (d && d != _m.mirror){
					TmenuHandle* p = d->parent();
					if (!p || n > MAX_DEPTH) return false;
					int idx = p->indexOf(d);
					if (idx < 0) return false;
					rev[n++] = static_cast<TpathEntry>(idx);
					d = p;
				}
				if (!d) return false;
				for (int i = 0; i<n; i++) _c.path[i] = rev[n-1-i];
				_c.pathLen = static_cast<dtypes::uint8>(n);
				_c.pathKnown = true;
				return true;
			}

			Tconn* connFor(Tdescr* _target, Role _role){
				for (auto& c : Fconns)
					if (c.state != Cstate::free && c.target == _target && c.role == _role && !c.binding) return &c;
				return nullptr;
			}

			bool isOwnObj(TobjectEvent* _oe){
				for (auto& c : Fconns)
					if (&c.obj == _oe) return true;
				return false;
			}

			bool observed(TmenuHandle* _mh){
				for (auto it = _mh->events()->iterator(); it.hasCurrent(); it.jumpToNext())
					if (!isOwnObj(it.current())) return true;
				for (auto it = _mh->iterator(); it.hasCurrent(); it.jumpToNext()){
					Tdescr* d = it.current();
					if (!d->isStruct() && d->callbacks()->hasElements()) return true;
				}
				return false;
			}

			/** a connection with a server port of _m that nobody needs any more (lingering, no link) */
			bool reusable(Tconn& _c, Tmember* _m){
				return _c.state == Cstate::idle && _c.member == _m && _c.serverPort && !_c.await && !_c.backoff
					&& !_c.binding && _c.role != Role::binding && !_c.objLinked && _c.linkTime == NO_LINK
					&& !_c.wantOn && !(_c.wantTypes && !_c.typesDone);
			}

			/**
			 * a connection for _target (struct or string of the mirror) with its path: a
			 * server port of the same member that nobody needs any more is taken over (with
			 * its connection: the server knows our port), so that opening a menu level by
			 * level and observing what was opened goes over one port; else a free one.
			 * nullptr: none free or no path
			 */
			Tconn* takeConn(Tmember* _m, Tdescr* _target, Role _role){
				Tconn* c = nullptr;
				for (auto& r : Fconns){
					if (!reusable(r,_m)) continue;
					Tport sp = r.serverPort;
					freeConn(r);
					initConn(r,_m,_target,_role);
					r.serverPort = sp;
					c = &r;
					break;
				}
				if (!c) c = allocConn(_m,_target,_role);
				if (!c) return nullptr;
				if (pathOf(_target,*_m,*c)) return c;
				if (c->serverPort){
					//nothing wanted: lingers and closes its port
					c->target = nullptr;
					kick(*c);
				}
				else freeConn(*c);
				return nullptr;
			}

			/**
			 * a path below _s is wanted (_rest: rest of a text path, starting with the name
			 * missing in _s): load the levels along it one after the other without waiting
			 * for the next request, including the struct the path ends with (its types are
			 * usually asked for next). Stops at a name that is not there or not a struct.
			 */
			void wantPath(sdds::dyn::TdynStruct* _s, const char* _rest, int _len){
				for (int depth = 0; _s && depth <= MAX_DEPTH; depth++){
					if (_s->loadState() != sdds::dyn::TdynStruct::LoadState::loaded){
						requestLoad(_s);
						Tconn* c = connFor(_s,Role::main);
						if (!c || !c->wantTypes || c->typesDone) return;
						c->ahead.clear();
						for (int i = 0; i<_len; i++){
							if (!c->ahead.push(_rest[i])){ c->ahead.free(); break; }
						}
						return;
					}
					//names may contain '-' (alias "moto485h-001266"): the whole name first; else
					//the name in front of a '-' (a range "first-last" starts there), from the right
					int n = 0;
					while (n < _len && _rest[n] != '/' && _rest[n] != '.' && _rest[n] != '=' && _rest[n] != '?') n++;
					if (n == 0) return;
					Tdescr* d = _s->find(TsubStringRef(_rest,n));
					if (!d){
						int k = n-1;
						for (; k > 0; k--){
							if (_rest[k] != '-') continue;
							d = _s->find(TsubStringRef(_rest,k));
							if (d) break;
						}
						if (!d || !d->isStruct()) return;
						n = k;		//the path ends with this struct (a range in it follows)
					}
					if (!d->isStruct()) return;
					_s = static_cast<sdds::dyn::TdynStruct*>(static_cast<Tstruct*>(d)->value());
					if (n < _len && _rest[n] == '/'){
						_rest += n+1;
						_len -= n+1;
					}
					else _len = 0;		//the path ends with this struct (or goes on with a range in it)
				}
			}

			void requestLoad(sdds::dyn::TdynStruct* _s){
				if (_s->loadState() != sdds::dyn::TdynStruct::LoadState::unloaded) return;
				Tmember* m = memberOf(_s);
				if (!m) return;
				Tconn* c = connFor(_s,Role::main);
				if (!c){
					c = takeConn(m,_s,Role::main);
					if (!c) return;		//no connection free: stays unloaded, asked for again later
				}
				c->wantTypes = true;
				c->typesDone = false;
				_s->setLoadState(sdds::dyn::TdynStruct::LoadState::loading);
				kick(*c);
			}

			/** wanted link of one connection of a struct (or none) */
			void want(Tmember& _m, Tdescr* _target, Role _role, bool _on, int _first, int _last, dtypes::uint8 _time){
				Tconn* c = connFor(_target,_role);
				if (!_on){
					if (c && c->wantOn){
						c->wantOn = false;
						kick(*c);
					}
					return;
				}
				if (!c){
					c = takeConn(&_m,_target,_role);
					if (!c) return;
					c->typesDone = true;
				}
				if (c->wantOn && c->wantFirst == _first && c->wantLast == _last && c->wantTime == _time) return;
				c->wantOn = true;
				c->wantFirst = static_cast<dtypes::uint8>(_first);
				c->wantLast = static_cast<dtypes::uint8>(_last);
				c->wantTime = _time;
				//current again with the first data of the new link; a link still active with
				//the same range and time (lingering, observed again) is not requested again
				bool same = c->state == Cstate::active && c->linkFirst == c->wantFirst && c->linkLast == c->wantLast && c->linkTime == c->wantTime;
				if (_role != Role::string && !same) setValuesPending(*c,true);
				kick(*c);
			}

			/** shorter wish of two link times (0 = none = on change) */
			static dtypes::uint8 faster(dtypes::uint8 _a, dtypes::uint8 _b){ return _a < _b ? _a : _b; }

			/**
			 * links of a struct of the mirror from its observers: range = union of the
			 * observed entries; on change if one observer wants it, else the shortest
			 * timed wish; entries with limitUpdate in a timed link of their own
			 */
			void updateLinks(TmenuHandle* _mh){
				if (Fresetting || !Froot || _mh == Froot) return;
				Tmember* m = memberOf(_mh);
				if (!m) return;
				auto s = static_cast<sdds::dyn::TdynStruct*>(_mh);
				if (s->loadState() != sdds::dyn::TdynStruct::LoadState::loaded){
					if (observed(_mh)) requestLoad(s);
					return;
				}
				int count = _mh->childCount();
				int chFirst = MAX_ITEMS, chLast = -1, liFirst = MAX_ITEMS, liLast = -1;
				bool onChange = false;
				dtypes::uint8 timed = 0xFF;
				int idx = 0;
				for (auto it = _mh->iterator(); it.hasCurrent(); it.jumpToNext(), idx++){
					Tdescr* d = it.current();
					bool obs = false;
					bool obsOnChange = false;
					dtypes::uint8 obsTimed = 0xFF;
					if (!d->isStruct() && d->callbacks()->hasElements()){ obs = true; obsOnChange = true; }
					for (auto eit = _mh->events()->iterator(); eit.hasCurrent(); eit.jumpToNext()){
						auto oe = eit.current();
						if (isOwnObj(oe)) continue;
						if (idx < oe->firstObserved() || idx > oe->lastObserved()) continue;
						obs = true;
						if (oe->isTimed()) obsTimed = faster(obsTimed,oe->linkTime());
						else obsOnChange = true;
					}
					if (!obs) continue;
					if (d->option().limitUpdate()){
						if (idx < liFirst) liFirst = idx;
						liLast = idx;
					}
					else{
						if (idx < chFirst) chFirst = idx;
						chLast = idx;
						if (obsOnChange) onChange = true;
						else timed = faster(timed,obsTimed);
					}
				}
				(void)count;
				dtypes::uint8 chTime = onChange || timed == 0xFF ? static_cast<dtypes::uint8>(sdds::TlinkTime::ON_CHANGE) : timed;
				want(*m,_mh,Role::main,chLast >= 0,chFirst,chLast,chTime);
				want(*m,_mh,Role::timed,liLast >= 0,liFirst,liLast,sdds::TlinkTime::INT_100ms);
			}

			bool stringObserved(Tdescr* _str){
				if (_str->callbacks()->hasElements()) return true;
				auto evs = static_cast<TarrayBase*>(_str)->events();
				for (auto it = evs->iterator(); it.hasCurrent(); it.jumpToNext())
					if (!isOwnObj(it.current())) return true;
				return false;
			}

			void updateStringLink(Tdescr* _str){
				if (Fresetting || !Froot) return;
				Tmember* m = memberOf(_str);
				if (!m) return;
				want(*m,_str,Role::string,stringObserved(_str),0,sdds::TrangeItem_max,sdds::TlinkTime::ON_CHANGE);
			}

		public:
			void onTreeEvent(sdds::TreeEvent _ev, Tdescr* _node) override {
				if (!Froot || !_node || Fresetting) return;
				if (_node == Froot || !_node->isWithin(Froot)) return;
				if (_ev == sdds::TreeEvent::observersChanged){
					if (_node->isStruct()){
						updateLinks(static_cast<Tstruct*>(_node)->value());
						return;
					}
					if (_node->type() == sdds::Ttype::STRING) updateStringLink(_node);
					if (_node->parent()) updateLinks(_node->parent());
					return;
				}
				if (_ev == sdds::TreeEvent::childrenRequested && _node->isStruct()){
					auto mh = static_cast<Tstruct*>(_node)->value();
					if (mh != Froot) requestLoad(static_cast<sdds::dyn::TdynStruct*>(mh));
				}
			}

			void onPathRequested(Tdescr* _struct, const char* _rest, int _len) override {
				if (!Froot || !_struct || Fresetting) return;
				if (_struct == Froot || !_struct->isWithin(Froot)) return;
				auto mh = static_cast<Tstruct*>(_struct)->value();
				if (mh == Froot) return;
				wantPath(static_cast<sdds::dyn::TdynStruct*>(mh),_rest,_len);
			}
#endif

		public:
			TvbusClient(){
				for (auto& c : Fconns) resetTypes(c);
			}

			~TvbusClient(){
				for (auto& c : Fconns) freeConn(c);
#if SDDS_DYNAMIC_TREE
				if (Froot){
					Fresetting = true;
					sdds::dyn::destroy(Froot);
					Froot = nullptr;
				}
				for (auto& m : Fmembers) m.enums.clear();
#endif
			}

			TvbusClient(const TvbusClient&) = delete;
			TvbusClient& operator=(const TvbusClient&) = delete;

			void init(Tthread* _thread){
				Fthread = _thread;
				Fstart = now();
				initEvent(Ftick,_thread,FIRST_PORT);
				Ftick.setTimeEvent(Ttiming::TICK);
				for (auto& c : Fconns){
					initEvent(c.ev,_thread,portOf(c));
					c.obj.setOwner(_thread);
					initEvent(*c.obj.event(),_thread,portOf(c));
				}
#if SDDS_DYNAMIC_TREE
				sdds::TtreeListener::add(*this);
#endif
			}

#if SDDS_DYNAMIC_TREE
			/**
			 * the mirror: a struct with one (unloaded) struct per member, created on the
			 * first call; the application attaches it to its tree. Nodes below may
			 * disappear at any time (TreeEvent::removing): keep them with sdds::Tref.
			 */
			TmenuHandle* mirror(const char* _name){
				if (!Froot){
					Froot = sdds::dyn::createStruct(_name,strlen(_name));
					if (Froot){
						//members still coming in (MEMBER_SETTLE): unknown names are not invalid yet
						if (!elapsed(Fstart,Ttiming::MEMBER_SETTLE) || !Fthread)
							Froot->setLoadState(sdds::dyn::TdynStruct::LoadState::loading);
						for (auto& m : Fmembers){
							if (!m.used || m.mirror) continue;
							m.mirror = sdds::dyn::createStruct(m.alias,strlen(m.alias));
							if (!m.mirror) continue;
							m.mirror->setLoadState(sdds::dyn::TdynStruct::LoadState::unloaded);
							m.mirror->setValuesPending(true);
							Froot->addDescr(m.mirror);
						}
					}
				}
				return Froot;
			}
			TmenuHandle* tree(){ return Froot; }
#endif

			/** a binding (declared statically by the application; never removed) */
			void addBinding(TvbusBinding& _b){
				for (auto b = Fbindings; b; b = b->FnextBinding)
					if (b == &_b) return;
				_b.FnextBinding = Fbindings;
				_b.FnextWhoIs = now();
				Fbindings = &_b;
			}

			Tmember* member(const char* _alias){ return findMember(_alias); }
			int memberCount(){
				int n = 0;
				for (auto& m : Fmembers) if (m.used) n++;
				return n;
			}
			/** connections in use (for tests and the menu) */
			int connCount(){
				int n = 0;
				for (auto& c : Fconns) if (c.state != Cstate::free) n++;
				return n;
			}
			/** connections in use with an open server port */
			int openPorts(){
				int n = 0;
				for (auto& c : Fconns) if (c.state != Cstate::free && c.serverPort) n++;
				return n;
			}

			/************************************************************************
			 * interface for the spike
			 */

			template <class TaddrArg>
			void onMember(TmemberEvent _ev, const TaddrArg& _addr, dtypes::uint16 _treeCS, TsubStringRef& _alias){
				switch (_ev){
					case TmemberEvent::alive:{
						Tmember* m = findMember(_alias);
						if (!m){
							addMember(_alias,_addr,_treeCS);
							return;
						}
						m->lastSeen = now();
						if (m->addr != _addr || m->treeCS != _treeCS){
							m->addr = _addr;
							m->treeCS = _treeCS;
							resetMember(*m);
						}
						return;
					}
					case TmemberEvent::restart:{
						Tmember* m = _alias.length() ? findMember(_alias) : findMemberByAddr(_addr);
						if (m) resetMember(*m);
						return;
					}
					case TmemberEvent::leave:{
						Tmember* m = findMember(_alias);
						if (m) removeMember(*m);
						return;
					}
				}
			}

			ThandleMessageRes handleMessage(TprotStream& _ps){
				Tconn* c = connByPort(_ps.port());
				if (!c || c->state == Cstate::free || !c->member) return ThandleMessageRes::handled;
				if (_ps.source() != c->member->addr) return ThandleMessageRes::handled;
				c->lastRx = now();
				c->member->lastSeen = now();
				switch (_ps.func()){
					case TvbusProtocoll::func_error: onError(*c,_ps); break;
					case TvbusProtocoll::port_open & ~TvbusProtocoll::request: onOpenAnswer(*c,_ps); break;
					case TvbusProtocoll::port_close & ~TvbusProtocoll::request: onCloseAnswer(*c); break;
					case TvbusProtocoll::dns: onDnsAnswer(*c,_ps); break;
					case TvbusProtocoll::ds_type: onType(*c,_ps); break;
					case TvbusProtocoll::ds_link: onData(*c,_ps); break;
					default: break;		//port keepalive
				}
				return ThandleMessageRes::handled;
			}

			/** err_invalidPort carries the server port of one of our connections */
			ThandleMessageRes handleError(TprotStream& _ps){
				for (auto& c : Fconns){
					if (c.state == Cstate::free || !c.member || !c.serverPort) continue;
					if (c.serverPort != _ps.port() || _ps.source() != c.member->addr) continue;
					c.lastRx = now();
					lostPort(c);
					return ThandleMessageRes::handled;
				}
				return ThandleMessageRes::notMyBusiness;
			}

			/** bootloader notification on the bus: the module with this serial restarts */
			ThandleMessageRes handlePort0(TprotStream& _ps){
				if (_ps.func() != TvbusProtocoll::bl_notification) return ThandleMessageRes::notMyBusiness;
				if (!_ps.readOfs(4)) return ThandleMessageRes::handled;		//version, device id
				auto serial = _ps.readString();
				Tmember* m = findMember(serial);
				if (m) resetMember(*m);
				return ThandleMessageRes::handled;
			}

			void execute(Tevent* _ev, TprotStream& _ps){
				if (_ev == &Ftick) return tick(_ps);
				Tconn* c = connByPort(TcommThreadDefs::eventPort(_ev));
				if (!c || c->state == Cstate::free) return;
				if (_ev == c->obj.event()){
					//local change of the target: written back (no echo: values of the other side suspend this event)
					TobjectEvent* oe = TobjectEvent::retrieve(_ev);
					if (oe->first() > oe->last()) return;
					if (c->role == Role::string){
						//changed (again): written from the start
						c->wrFirst = 0;
						c->wrLast = 0xFFFF;
					}
					else if (c->hasWrite()){
						if (oe->first() < c->wrFirst) c->wrFirst = oe->first();
						if (oe->last() > c->wrLast) c->wrLast = oe->last();
					}
					else{
						c->wrFirst = oe->first();
						c->wrLast = oe->last();
					}
					if (c->state == Cstate::active && !c->await && !c->backoff) step(*c,_ps);
					return;
				}
				if (_ev != &c->ev) return;
				if (c->await) return onTimeout(*c,_ps);
				c->backoff = false;
				step(*c,_ps);
			}
	};

}

#endif
