#ifndef UDNS_H
#define UDNS_H

#include "uCommThread.h"
#include "uVbusProtocol.h"

template <class TprotStream>
class Tdns{
	typedef TcommThreadDefs::ThandleMessageRes ThandleMessageRes;

	private:
		typedef typename TprotStream::t_prot_port Tport;
		typedef typename TprotStream::t_prot_addr Taddr;
		typedef typename TprotStream::t_path_entry t_path_entry; 
		typedef typename TprotStream::t_path_length t_path_length; 
		typedef typename TprotStream::BinLocator TbinLocator;
		typedef typename TprotStream::t_prot_error t_prot_error;

		/**
		 * a name (_token) is missing in _parent: loading (partly loaded tree, requested
		 * together with the rest of the path from _token on, so that the owner can load
		 * along it) or invalid
		 */
		static t_prot_error missingError(TmenuHandle* _parent, TsubStringRef& _token, TsubStringRef& _path){
#if SDDS_DYNAMIC_TREE
			if (_parent->childrenPending()){
				const char* end = _path.c_str() + _path.length();
				sdds::requestPath(_parent,_token.c_str(),static_cast<int>(end - _token.c_str()));
				return TvbusProtocoll::err_loading;
			}
#endif
			(void)_parent; (void)_token; (void)_path;
			return TvbusProtocoll::err_invalidPath;
		}
	public:
		void handleDnsReq(TprotStream& _msg,  TmenuHandle* _root){
			Tport clientPort = 0;
			if (!_msg.readVal(clientPort)) return;
			_msg.setReturnHeader(clientPort);

			//scan tree with bin path
			auto pos = _msg.readPos();
			TbinLocator l;
			auto res = l.locate(_msg,_root);
			if (res != TbinLocator::Tresult::isStruct && res != TbinLocator::Tresult::isArray)
				return _msg.buildErrMsg(TprotStream::pathError(res),clientPort);
			
			//move bin path to correct postion in output
			_msg.setReadPos(pos);
			pos = _msg.writePos();
			t_path_length length = 0;
			_msg.readVal(length);
			_msg.writeVal(length);
			_msg.move(length*sizeof(t_path_entry));

			TsubStringRef pathStr = _msg.getText();
			Tokenizer<TsubStringRef> t(pathStr);
			if (!t.hasNext()) return _msg.buildErrMsg(TvbusProtocoll::err_invalidPath,clientPort);
			
			bool firstItemFound = false;
			switch(pathStr.curr()){
				case '-' :
					firstItemFound = true;
					_msg.setWritePos(_msg.writePos()-1*sizeof(t_path_entry));
					t.next();
					break;
				case '/' : t.next();
					/* fall through */
				default:
					_msg.setWritePos(_msg.writePos()-2*sizeof(t_path_entry));
			}

			/**
			 * at the moment it is not allowed to traverse into arrays
			 * this will become necessary if we implement array of structs
			 */
			if (l.result()->isArray()) return _msg.buildErrMsg(TvbusProtocoll::err_invalidPath,clientPort);

			Tdescr* d = nullptr;
			TmenuHandle* parent = static_cast<Tstruct*>(l.result())->value();
			if (!firstItemFound){
				do{
					auto token = t.next();
					t_path_entry idx = parent->find(token,d);
					if (!d) return _msg.buildErrMsg(missingError(parent,token,pathStr),clientPort);
					_msg.writeVal(idx);
					if (t.curr() == '-'){
						firstItemFound = true;
						break;
					}
					if (!d->isStruct()) break;
					parent = static_cast<Tstruct*>(d)->value();
				} while (t.hasNext());
			}
			
			//sub/subsub-var
			if (firstItemFound){
				auto token = t.next();
				t_path_entry idx = parent->find(token,d);
				if (!d) return _msg.buildErrMsg(missingError(parent,token,pathStr),clientPort);
				_msg.setReadPos(_msg.writePos()-sizeof(t_path_entry));
				t_path_entry firstIdx = 0;
				_msg.readVal(firstIdx);
				if (idx < firstIdx || t.hasNext()) 
					return _msg.buildErrMsg(TvbusProtocoll::err_invalidPath,clientPort);
				_msg.writePathEntry(idx-firstIdx+1);
			}

			//if not firstItemFound d must be assigned and rather be a struct, array or a regular variable
			//sub
			//sub/
			else if (d->isStruct() || d->isArray()){
#if SDDS_DYNAMIC_TREE
				//a struct not loaded yet: its types are asked for next
				if (d->isStruct() && static_cast<Tstruct*>(d)->value()->childrenPending())
					sdds::requestChildren(d);
#endif
				_msg.writePathEntry(0);
				_msg.writePathEntry(dtypes::high<t_path_entry>());
			}

			//sub/var
			else{
				if (t.hasNext()) 
					return _msg.buildErrMsg(TvbusProtocoll::err_invalidPath,clientPort);
				_msg.writePathEntry(1);
			}
			
			//finally set length of binary string and reply
			auto p = _msg.writePos();
			length = (p-(pos+sizeof(t_path_length)))/sizeof(t_path_entry);
			_msg.writeValToOfs(pos,length);
			_msg.setSendPending();
		}

		ThandleMessageRes handleMessage(TprotStream& _ps,  TmenuHandle* _root){
			switch (_ps.func()){
				case TvbusProtocoll::dns_req: 
					handleDnsReq(_ps,_root);
					return ThandleMessageRes::handled;
			}
			return ThandleMessageRes::notMyBusiness;
		}

};

#endif
