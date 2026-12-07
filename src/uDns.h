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
		/**
		 * a token "first-last" that is no name of _parent: split at a '-' (from the right,
		 * the longest existing name first) where both parts are entries of _parent
		 * @return false if there is no such '-'; else _firstIdx and the name _last
		 */
#if SDDS_DYNAMIC_TREE
		static bool rangeAtDash(TmenuHandle* _parent, TsubStringRef& _token, t_path_entry& _firstIdx, TsubStringRef& _last){
			const char* n = _token.c_str();
			int len = _token.length();
			for (int k = len-1; k > 0; k--){
				if (n[k] != '-' || k+1 >= len) continue;
				Tdescr* first = nullptr;
				Tdescr* last = nullptr;
				int i = _parent->find(TsubStringRef(n,k),first);
				_parent->find(TsubStringRef(n+k+1,len-k-1),last);
				if (!first || !last) continue;
				_firstIdx = static_cast<t_path_entry>(i);
				_last = TsubStringRef(n+k+1,len-k-1);
				return true;
			}
			return false;
		}
#endif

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

			/*
			 * '-' marks a range "first-last" (sub/a-c: entries a to c of sub), but names of a
			 * dynamic tree may contain '-' as well (alias "moto485h-001266"): there the
			 * tokenizer keeps '-' in the names, a name that does not exist is split at a '-'
			 * (rangeAtDash); a static tree splits at '-' as before
			 */
			TsubStringRef pathStr = _msg.getText();
			Tokenizer<TsubStringRef> t(pathStr,!sdds::DASH_IN_NAMES);
			if (!t.hasNext()) return _msg.buildErrMsg(TvbusProtocoll::err_invalidPath,clientPort);
			
			bool firstItemFound = false;
			TsubStringRef lastToken;		//the last entry of a range
			switch(pathStr.curr()){
				case '-' :
					firstItemFound = true;
					_msg.setWritePos(_msg.writePos()-1*sizeof(t_path_entry));
					pathStr.next();		//the '-'
					lastToken = t.next();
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
					if (!d){
#if SDDS_DYNAMIC_TREE
						//the whole name may still come: no split before the level is loaded
						if (!parent->childrenPending() && rangeAtDash(parent,token,idx,lastToken)){
							_msg.writeVal(idx);
							firstItemFound = true;
							break;
						}
#endif
						return _msg.buildErrMsg(missingError(parent,token,pathStr),clientPort);
					}
					_msg.writeVal(idx);
					//static tree: '-' is a separator, the range ends with the next name
					if (t.curr() == '-'){
						firstItemFound = true;
						lastToken = t.next();
						break;
					}
					if (!d->isStruct()) break;
					parent = static_cast<Tstruct*>(d)->value();
				} while (t.hasNext());
			}
			
			//sub/subsub-var
			if (firstItemFound){
				t_path_entry idx = parent->find(lastToken,d);
				if (!d) return _msg.buildErrMsg(missingError(parent,lastToken,pathStr),clientPort);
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
