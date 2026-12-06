#ifndef UDATASERVER_H
#define UDATASERVER_H

#include "uCommThread.h"
#include "uVbusProtocol.h"
#include "uConnections.h"
#include "uVbusValues.h"

template <class TprotStream>
class TdataServer : public TmenuHandle, public TcommThread<TcommThreadDefs::ID_DATASERVER>{
	private:
		typedef typename TprotStream::t_prot_port Tport;
		typedef typename TprotStream::t_prot_addr Taddr;
		typedef typename TprotStream::t_path_entry TpathEntry; 
		typedef typename TprotStream::t_path_length TpathLength; 
		typedef typename TprotStream::t_prot_msgCnt TmsgCnt; 
		typedef typename TprotStream::BinLocator TbinLocator;
		typedef typename TprotStream::t_prot_type t_prot_type; 
		typedef vbusSpike::TtypeST<TprotStream> TypeST; 		
		typedef vbusSpike::Tconnection<TprotStream> Tconnection;
	public:
		TypeST FtypeST;

#if SDDS_DYNAMIC_TREE
		/** a type answer of port 0 into a subtree that is being removed stops */
		void dropWithin(Tdescr* _node){
			Tdescr* t = FtypeST.FtypeCurrItem;
			if (t && t->isWithin(_node)){
				FtypeST.FtypeCurrItem = nullptr;
				FtypeST.Fevent.reclaim();
			}
		}
#endif
		void init(Tthread* _thread){
			initEvent(FtypeST.Fevent,_thread);
			setMsgRequest(&FtypeST.Fevent,true);
			//FtypeST.Fevent.setMsgRequest(true);
		}

		//get owning thread of TdataServer for late initialization of events i.e. in linkRequest
		Tthread* owner(){ return FtypeST.Fevent.owner(); }

		void startTypeThread(TypeST& _typeST, const Taddr _clientAddr, const Tport _clientPort, TbinLocator& _l){
			_typeST.FtypeClientAddr = _clientAddr;
			_typeST.FtypeClientPort = _clientPort;
			_typeST.FtypeCurrItem = _l.firstItem();
			_typeST.FtypeLastItem = _l.lastItem();
			_typeST.FtypeCurrIdx = _l.firstItemIdx();
			_typeST.FtypeMsgCnt = 0;
			trigger(_typeST.Fevent);
		}

		/*		
		20 80 
		09 00	firstItemIdx 
		01 00 05 65 6E 75 6D 32	//type/opt/name 
		00	//typeExt reserved 
		16	//bufferSize 
		00	//idx 
		02 6F 6E 03 6F 66 66 04 69 64 6C 65 04 68 65 61 74 04 63 6F 6F 6C 
		*/
		bool writeEnums(TprotStream& _msg, TypeST& _typeST, TenumBase* en){
			_msg.writeByte(0x01);			//typeId of enum = 0x01 on bus protocol
			_msg.writeByte(en->option().raw());
			if (_typeST.FtypeEnumIdx == 0){
				_msg.writeString(en->name());
			}
			else{
				_msg.writeByte(0);
			}

			//int enBufferSize = en->enumBufferSize()-1;	//don't count \0 of last string for size
			//const char* pEnumBuf = en->enumBuffer();
			auto enumInfo = en->enumInfo();
			int enBufferSize = enumInfo.bufferSize-1;	//don't count \0 of last string for size
			const char* pEnumBuf = enumInfo.buffer;
			_msg.writeByte(0);		//typExt (future reserved)
			_msg.writeByte(enBufferSize);
			_msg.writeByte(_typeST.FtypeEnumIdx);

			while (_typeST.FtypeEnumIdx < enBufferSize){
				char c = pEnumBuf[_typeST.FtypeEnumIdx];
				if (c=='\0'){
					int enLength = strlen(pEnumBuf + _typeST.FtypeEnumIdx + 1);
					if (!_msg.writeByte(enLength)) return false;
				}
				else if (!_msg.writeByte(c)) return false;
				_typeST.FtypeEnumIdx++;
			}

			_typeST.FtypeEnumIdx = 0;
			return true;
		}

		void handleTypeThread(TprotStream& _msg, TypeST& _typeST){
			Tdescr* d = _typeST.FtypeCurrItem;
			if (!d) return;

			_msg.setHeader(_typeST.FtypeClientAddr,_typeST.FtypeClientPort,TvbusProtocoll::ds_type);
			_msg.writeVal(_typeST.FtypeMsgCnt++);
			_msg.writeVal(_typeST.FtypeCurrIdx);
			bool typeComplete = true;
			auto type = d->type();
			switch(type){
				case sdds::Ttype::ENUM: 
					typeComplete = writeEnums(_msg,_typeST,static_cast<TenumBase*>(d));
					break;
				case sdds::Ttype::STRING: 
					type = sdds::Ttype::STRUCT;
					/* fall through */
				default:
					_msg.writeVal(type);
					_msg.writeVal(d->option().raw());
					_msg.writeString(d->name());
			}				
			if (typeComplete){
				if (_typeST.FtypeCurrItem != _typeST.FtypeLastItem){
					_typeST.FtypeCurrItem = d->next();
					_typeST.FtypeCurrIdx++;
				}
				else
					_typeST.FtypeCurrItem = nullptr;
			}
			if(_typeST.FtypeCurrItem) 
				_typeST.Fevent.setTimeEvent(10);
			else _msg.msgCnt(_msg.msgCnt() | TvbusProtocoll::fLAST_MSG);

			_msg.setSendPending();
		}

		/** value of a node into the message (uVbusValues.h) */
		bool writeValueToStream(TprotStream& _msg, Tdescr* _val){
			return vbusSpike::values::write(_msg,_val);
		}

		bool writeValuesToStream(TprotStream& _msg, TmenuHandle* s, int _firstItemIdx, int _lastItemIdx){
			auto curr = s->get(_firstItemIdx);
			while (curr && _firstItemIdx++ <= _lastItemIdx){
				if (!writeValueToStream(_msg,curr)) return false;
				curr = curr->next();
			}
			return true;
		}

		/** value from the message into a node; readonly nodes are not written (uVbusValues.h) */
		bool writeValueToStruct(TprotStream& _msg, Tdescr* _val){
			return vbusSpike::values::read<true>(_msg,_val);
		}

		void writeValuesToStruct(TprotStream& _msg, TmenuHandle* s, int _firstItemIdx, Tport _port = 0){
			int nItemsWritten = 0;
			auto curr = s->get(_firstItemIdx);
			while (curr){
				if (!writeValueToStruct(_msg,curr)) break;
				curr->callbacks()->notify();
				nItemsWritten++;
				curr = curr->next();
			}
			s->events()->signal(_firstItemIdx,nItemsWritten,_port);
		}

		/**
		 * @brief handle message with func = ds_type_req
		 * 
		 * @param _msg streaming object
		 * @param _root ptr to the root object
		 */
		void handleTypeRequest(TprotStream& _msg,  TmenuHandle* _root, TypeST& _typeST){
			Tport clientPort;
			if (!_msg.readVal(clientPort)) return;

			//reply with error if this type thread is busy
			if (_typeST.FtypeCurrItem) return  _msg.buildErrMsg(TvbusProtocoll::err_serverBusy,clientPort);

			TbinLocator l;
			auto res = l.locate(_msg,_root);
			switch (res)
			{
				case TbinLocator::Tresult::isStruct:
					startTypeThread(_typeST,_msg.source(),clientPort,l);
					break;
				
				case TbinLocator::Tresult::isArray: {
					_msg.setReturnHeader(clientPort);
					_msg.writeMsgCnt(TvbusProtocoll::fLAST_MSG);
					_msg.writePathEntry(0);
					Tdescr* d = l.result(); 
					_msg.writeVal(d->typeId());
					_msg.writeVal(d->option().raw());
					_msg.writeString(d->name());
					_msg.setSendPending();
					break;
				}
				
				//reply with error in case of failure (loading: partly loaded tree, ask again)
				default:
					_msg.buildErrMsg(TprotStream::pathError(res),clientPort);
			}
		}

		/**
		 * @brief handle message with func = ds_link_req
		 * 
		 * @param _msg streaming object
		 * @param _root ptr to the root object
		 * @param _conn connection associated with the server port in the message 
		 */
		void handleLinkRequest(TprotStream& _msg,  TmenuHandle* _root, Tconnection* _conn){
			//reply with error for wrong path
			TbinLocator l;
			auto res = l.locate(_msg,_root);
			if (res != TbinLocator::Tresult::isStruct && res != TbinLocator::Tresult::isArray) 
				return _msg.buildErrMsg(TprotStream::pathError(res),_conn->clientPort());

			dtypes::uint8 linkTime = 0;
			sdds::TlinkTime lt;
			if (!_msg.readVal(linkTime) || !lt.load(linkTime)) 
				return _msg.buildErrMsg(TvbusProtocoll::err_invalidLinkTime,_conn->clientPort());

 			_conn->setupLink(owner(),_msg.port(),l,lt);
			setMsgRequest(_conn->FobjEvent.event(),true);
#if SDDS_DYNAMIC_TREE
			//a mirror without current values: on change they are sent when they arrive,
			//a timed link starts with its first period
			if (l.result()->isStruct() && l.menuHandle()->valuesPending()){
				if (_conn->linkTime().isTimed())
					_conn->FobjEvent.event()->setTimeEvent(_conn->linkTime().toMseconds());
			}
			else
#endif
			_conn->FobjEvent.signal(l.firstItemIdx(),l.lastItemIdx());
			_conn->FdataThread.resetBusy();
		}

		/**
		 * @brief handle message with funf = ds_link and write data to structure associated with the given port number
		 * 
		 * @param _msg streaming object
		 * @param _root ptr to the root object
		 * @param _conn connection associated with the server port in the message 
		 */
		void handleLinkData(TprotStream& _msg,  TmenuHandle* _root, Tconnection* _conn){
			TpathEntry firstIdx = 0;
			TmsgCnt msgCnt = 0;
			if (!_msg.readVal(msgCnt)) return;
			if (!_msg.readVal(firstIdx)) return;
			auto observedObj = _conn->FobjEvent.observedObj();
			if (!observedObj) return;
			if (observedObj->isStruct())
				writeValuesToStruct(_msg,static_cast<Tstruct*>(observedObj)->value(),firstIdx,_msg.port());
			else if (observedObj->type() == sdds::Ttype::STRING)
				writeStringPiece(_msg,_conn,static_cast<TstringBase*>(observedObj),firstIdx,msgCnt);
			else{
				arrayToDo();
			}
		}

		/**
		 * @brief a piece of a string written over its link, the same format the data
		 * thread sends: arraySize, then at firstIdx 0 the length byte and the first
		 * characters, later pieces continue at firstIdx = characters so far + 1.
		 *
		 * VBUS_STRING_BUFFER 1: the pieces are collected in a buffer of the connection
		 * and written to the string when complete; a piece that does not continue it
		 * drops the write, the string keeps its old value.
		 * VBUS_STRING_BUFFER 0: the pieces are put together in the string itself (no
		 * RAM); a piece that does not continue it is dropped, the string keeps what it
		 * got until the next complete write.
		 * The change is reported with the last piece only, without the echo to this link.
		 */
		void writeStringPiece(TprotStream& _msg, Tconnection* _conn, TstringBase* _str, TpathEntry _firstIdx, TmsgCnt _msgCnt){
			if (_str->option().readonly()) return;
			TpathEntry arraySize = 0;
			if (!_msg.readVal(arraySize)) return;
#if VBUS_STRING_BUFFER
			sdds::TstrBase& dst = _conn->FstrBuffer;
			if (_firstIdx == 0){
				if (!_msg.readOfs(1)) return;		//length of the string
				dst.clear();
				_conn->FstrBroken = false;
			}
			else if (_conn->FstrBroken || _firstIdx != dst.length() + 1){
				_conn->FstrBroken = true;
				dst.clear();
				return;
			}
#else
			(void)_conn;
			sdds::TstrBase& dst = _str->Fvalue;
			if (_firstIdx == 0){
				if (!_msg.readOfs(1)) return;		//length of the string
				dst.clear();
			}
			else if (_firstIdx != dst.length() + 1)
				return;
#endif
			char buf[32];
			while (_msg.bytesAvailableForRead() > 0){
				int n = _msg.bytesAvailableForRead();
				if (n > static_cast<int>(sizeof(buf))) n = sizeof(buf);
				_msg.readBytes(buf,n);
				dst.append(buf,static_cast<sdds::TstrBase::Tsize>(n));
			}
			if (!(_msgCnt & TvbusProtocoll::fLAST_MSG)) return;
#if VBUS_STRING_BUFFER
			_str->Fvalue.assign(dst.c_str(),dst.length());
			dst.clear();
#endif
			//report like TstringBase::signalEvents, without the echo to this link
			_str->Tdescr::signalEvents();
			_str->events()->signal(0,sdds::TrangeItem_max+1,_msg.port());
		}

		/**
		 * @brief handle message with func = ds_fpdw_req and write data to structure associated with the given path
		 * 
		 * @param _msg streaming object
		 * @param _root ptr to the root object
		 */
		void handleFPDW(TprotStream& _msg, TmenuHandle* _root){
			Tport clientPort;
			if (!_msg.readVal(clientPort)) return;

			/**
			 * UDP variant: a message counter follows the client port. Every chunk of a
			 * multi message write carries its own path (range), so it can be ignored.
			 */
			if (TprotStream::Tvariant::FPDW_HAS_MSGCNT){
				TmsgCnt msgCnt;
				if (!_msg.readVal(msgCnt)) return;
			}

			//reply with error for wrong path
			TbinLocator l;
			auto res = l.locate(_msg,_root);
			switch (res){
				case TbinLocator::Tresult::isStruct:
					writeValuesToStruct(_msg,l.menuHandle(),l.firstItemIdx());
					break;
				
				case TbinLocator::Tresult::isArray:{
					arrayToDo();
					/**
					 * arrayToDo:
					 * 
					 * at the moment we only partially handle strings. We have to implement
					 * generic array interface first in uTypedef.h in order to do it right.
					 */
					TstringBase* d = static_cast<TstringBase*>(l.result());
					if (d->option().readonly()) return;
					TpathEntry arrayLen;
					if (!_msg.readVal(arrayLen)) return;
					if (arrayLen > 0 && _msg.bytesAvailableForRead() < 1) return;
					if (1==1){
						//this doesn't work for long strings if we get multiple messages
						auto str = _msg.readString();
						d->setValue(str);
					} else{
						//this is not tested
						d->setValue(l.firstItemIdx(),_msg);
					}
					break;
				}
				
				default:
					return _msg.buildErrMsg(TprotStream::pathError(res),clientPort);
			}

			_msg.setReturnHeader(clientPort);
			_msg.setSendPending();
		}

		/**
		 * @brief handle message with func = ds_fpdr_req and read data associated with the given path
		 * 
		 * @param _msg streaming object
		 * @param _root ptr to the root object
		 */
		void handleFPDR(TprotStream& _msg, TmenuHandle* _root){
			Tport clientPort;
			if (!_msg.readVal(clientPort)) return;

			//reply with error for wrong path
			TbinLocator l;
			auto res = l.locate(_msg,_root);
			switch (res){
				case TbinLocator::Tresult::isStruct:
					_msg.setReturnHeader(clientPort);
					_msg.setWritePos(TprotStream::HEADER_SIZE);
					_msg.writeMsgCnt(0x80);
					_msg.writePathEntry(l.firstItemIdx());
					writeValuesToStream(_msg,l.menuHandle(),l.firstItemIdx(),l.lastItemIdx());
					_msg.setSendPending();
					break;
				
				case TbinLocator::Tresult::isArray:{
					arrayToDo();
					break;
				}
				
				default:
					return _msg.buildErrMsg(TprotStream::pathError(res),clientPort);
			}
		}

		/**
		 * @brief handle a message with serverPort != 0
		 * 
		 * @param _msg streaming object
		 * @param _root ptr to the root object
		 * @param _conn connection associated with the server port in the message 
		 * @return ThandleMessageRes 
		 */
		ThandleMessageRes handleMessage(TprotStream& _msg, TmenuHandle* _root, Tconnection* _conn){
			switch (_msg.func()){
				case TvbusProtocoll::ds_link: 
					handleLinkData(_msg,_root,_conn);
					break;

				case TvbusProtocoll::ds_link_req: 
					handleLinkRequest(_msg,_root,_conn);
					break;

				/**
				 * type request on a server port: the connection's own type thread
				 * (VBUS_TYPE_REQ_PER_CONNECTION), else the server's one if the variant allows
				 * requests on a port (UDP: the old VBUS software sends them on the port it
				 * got from port_open; the 485 host sets the port to 0)
				 */
				case TvbusProtocoll::ds_type_req: 
#if VBUS_TYPE_REQ_PER_CONNECTION
					if (!_conn->FtypeThread.FtypeCurrItem){
						initEvent(_conn->FtypeThread.Fevent,owner());
						setMsgRequest(&_conn->FtypeThread.Fevent,true);
						TcommThreadDefs::eventPort(&_conn->FtypeThread.Fevent,_msg.port());
					}
					handleTypeRequest(_msg,_root,_conn->FtypeThread);
#else
					if (!TprotStream::Tvariant::TYPE_REQ_ON_PORT) return ThandleMessageRes::notMyBusiness;
					handleTypeRequest(_msg,_root,FtypeST);
#endif
					break;
				
				default : return ThandleMessageRes::notMyBusiness; 
			}
			return ThandleMessageRes::handled;
		}
		
		/**
		 * @brief handle a message with port = 0 
		 * 
		 * @param _msg streaming object
		 * @param _root ptr to the root object
		 * @return ThandleMessageRes 
		 */
		ThandleMessageRes handleMessage(TprotStream& _msg, TmenuHandle* _root){
			switch (_msg.func()){
				case TvbusProtocoll::ds_type_req: 
					handleTypeRequest(_msg,_root,FtypeST);
					break;

				case TvbusProtocoll::ds_fpdw_req:
					handleFPDW(_msg,_root);
					break;

				case TvbusProtocoll::ds_fpdr_req:
					handleFPDR(_msg,_root);
					break;
				
				default : return ThandleMessageRes::notMyBusiness; 
			}
			return ThandleMessageRes::handled;
		}

		void dataThreadNextRun(TprotStream& _msg, Tconnection* _conn, TpathEntry _currIdx, TpathEntry _lastIdx, dtypes::uint8 _msgCnt){
			if (_msgCnt == 0 && _conn->FdataThread.busy()) return;
			_conn->FdataThread.FmsgCnt = _msgCnt+1;
			_conn->FdataThread.FcurrIdx = _currIdx;
			_conn->FdataThread.FlastIdx = _lastIdx;
			setMsgRequest(&_conn->FdataThread.Fevent,true);
			_conn->FdataThread.Fevent.setTimeEvent(10);
			_msg.msgCnt(_msgCnt);
			_msg.setSendPending();
		}

		/**
		 * @brief write binary data to the given stream starting form currIdx to lastIdx until there's no
		 * more space or the job is done
		 * 
		 * @param _msg 
		 * @param _conn 
		 * @param currIdx 
		 * @param lastIdx 
		 * @param _msgCnt 
		 * @param _struct
		 * @return true if all data is written
		 * @return false if there's some data left and we have to run it again
		 */
		bool builLinkDataMsgStruct(TprotStream& _msg, Tconnection* _conn, TpathEntry currIdx, TpathEntry lastIdx, dtypes::uint8 _msgCnt, TmenuHandle* _struct){
			auto mh = _struct;
			auto curr = mh->get(currIdx);
			if (!curr) return true;
			
			do{
				if (!writeValueToStream(_msg,curr)){
					dataThreadNextRun(_msg,_conn,currIdx,lastIdx,_msgCnt);
					return false; //don't stop dataThread
				}
				if (currIdx++ >= lastIdx) break;
				curr = curr->next();
			} while(curr);

			_msg.setSendPending();
			return true;
		}
		
		/**
		 * @brief write binary data to the given stream starting form currIdx to lastIdx until there's no
		 * more space or the job is done
		 * 
		 * @param _msg 
		 * @param _conn 
		 * @param currIdx 
		 * @param lastIdx 
		 * @param _msgCnt 
		 * @return true if all data is written
		 * @return false if there's some data left and we have to run it again
		 */
		bool builLinkDataMsg(TprotStream& _msg, Tconnection* _conn, TpathEntry _currIdx, TpathEntry _lastIdx, dtypes::uint8 _msgCnt){
			_msg.setHeader(_conn->clientAddr(),_conn->clientPort(),TvbusProtocoll::ds_link);
			_msg.writeMsgCnt(_msgCnt | TvbusProtocoll::fLAST_MSG);				
			_msg.writeVal(_currIdx);							//itemIdx (ofs in array buffer)				

			auto observedObj = _conn->FobjEvent.observedObj();
			/**
			 * observedObj cannot be null at this point if everything works as expected
			 * anyway jump out if something is  wrong
			 */
			if (!observedObj) return true;

			if (observedObj->isStruct()) {
				return builLinkDataMsgStruct(_msg,_conn,_currIdx,_lastIdx,_msgCnt,static_cast<Tstruct*>(observedObj)->value());
			}
			else if (observedObj->type() == sdds::Ttype::STRING) {
				TstringBase* str = static_cast<TstringBase*>(observedObj);			

				_msg.ctrl(TvbusProtocoll::ctrl_arrayFlag);
				//special treatment for strings due to nullterminated strings in C we have to adjust things
				auto strLen = str->length();
				auto arrayLen = strLen;
				auto arrayPtr = str->c_str();						//this is an invalid ptr but will be corrected by adding currIdx != 0
				_msg.writePathEntry(arrayLen+1);					//arraySize (including length of str)
				int bufElementIdx;
				if (_currIdx == 0){
					_msg.writeByte(strLen);							//this is the first byte of the array of char
					if (strLen == 0){
						_msg.setSendPending();
						return true;
					}
					_currIdx=1;
					bufElementIdx = 0;
				} else bufElementIdx = _currIdx-1;

				/**
				 * from now on this code is valid for all array types
				 * - arrayPtr points to the start of the array. 
				 * - bufElementIdx is the idx of the next element to be transmitted in the array pointed to by arrayPtr
				 * - currIdx is the idx of the element pointed to by arrayPtr in terms of protocoll (usually the same as bufElementIdx but not for strings)
				 * - arrayLen is the number of elements available in the array
				 */	

				/**
				 * this can only happen in the following scenario:
				 * 		the size has beed decreased since last run of dataThread i.e. a dataThread has been started
				 * 		for the string "012345678901234567890123456789" and we have transmitted the first bytes "01234567890123456789012".
				 * 		After 10ms we come here again. In the meanwhile the string was set to "xyz". This has triggered a message with "xyz"
				 * 		and we can just stop the thread here without sending a message.
				 * 		toDo: what happens if the length has been decreased but we still have to send multiple messages?
				 */
				if (bufElementIdx >= arrayLen) return true;			//no message and kill dataThread
				
				auto valSize = observedObj->valSize();
				auto nElmentsToTransmit = arrayLen-bufElementIdx;
				arrayPtr += bufElementIdx * valSize;
				int n = _msg.spaceAvailableForWrite()/valSize;		//how many elements can fit into buffer
				if (nElmentsToTransmit > n){
					dataThreadNextRun(_msg,_conn,_currIdx+n,_lastIdx,_msgCnt);
					_msg.writeBytesNoCheck(arrayPtr,n*valSize);
					return false;	//don't stop dataThread
				} 
				_msg.writeBytesNoCheck(arrayPtr,nElmentsToTransmit*valSize);
				_msg.setSendPending();
				return true;
			}
			return true;
		}

		/**
		 * @brief execute thread for port 0
		 * 
		 * @param _ev 
		 * @param _msg 
		 * @return constexpr TexecRes 
		 */
		constexpr void execute(Tevent* _ev, TprotStream& _msg){
			if (_ev == &FtypeST.Fevent)
				handleTypeThread(_msg,FtypeST);
		}

		/**
		 * @brief execute thread with associated connection
		 * 
		 * @param _ev 
		 * @param _msg 
		 * @param _conn 
		 * @return constexpr TexecRes 
		 */
		constexpr void execute(Tevent* _ev, TprotStream& _msg, Tconnection* _conn){
			if (_conn->isDataEvent(_ev)){
				auto ev = TobjectEvent::retrieve(_ev);
				if (_conn->linkTime().isTimed()){
					if (builLinkDataMsg(_msg,_conn,ev->firstObserved(),ev->lastObserved(),0))
						_ev->setTimeEvent(_conn->linkTime().toMseconds());
				}else
					builLinkDataMsg(_msg,_conn,ev->first(),ev->last(),0);
			}

#if VBUS_TYPE_REQ_PER_CONNECTION
			else if (_ev == &_conn->FtypeThread.Fevent){
				handleTypeThread(_msg,_conn->FtypeThread);
			}
#endif

			else if (_ev == &_conn->FdataThread.Fevent){
				if (builLinkDataMsg(_msg,_conn,_conn->FdataThread.FcurrIdx,_conn->FdataThread.FlastIdx,_conn->FdataThread.FmsgCnt)){
					_conn->FdataThread.resetBusy();
					if (_conn->linkTime().isTimed())
						_conn->FobjEvent.event()->setTimeEvent(_conn->linkTime().toMseconds());
				}
			}
		}
};

#endif
