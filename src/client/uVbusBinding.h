#ifndef UVBUSBINDING_H
#define UVBUSBINDING_H

/**
 * @file uVbusBinding.h
 * @brief binding of a local (static) struct to a struct of another member, no heap
 *
 * The application declares the binding statically and gives it to a vBus client
 * (TvbusClient::addBinding). The client finds the member by its alias, resolves the
 * text path (DNS), compares the type description of the remote struct message by
 * message with the local struct (number of entries, type and name of each; options
 * are ignored) and links it: values of the other side are written into the local
 * struct, local changes are written back. A mismatch stops the binding (state
 * typeMismatch) until the member restarts or its tree checksum changes.
 *
 * Strings inside a bound struct are compared but their values are not linked (the
 * mirror of TvbusClient links strings over their own connection).
 */

#include "uTypedef.h"

namespace vbusSpike{

	/** state of a binding (sdds_enum cannot be used inside a class template) */
	sdds_enum(idle,searching,connecting,active,typeMismatch,pathInvalid) TvbusBindingState;

	class TvbusBinding : public TmenuHandle{
		template <class, int, int, class> friend class TvbusClient;

		const char* Fname;
		TmenuHandle* Flocal;
		const char* Falias;
		const char* Fpath;
		dtypes::uint8 FlinkTime;
		TvbusBinding* FnextBinding = nullptr;
		void* Fconn = nullptr;					//connection of the client while it runs
		dtypes::TtickCount FnextWhoIs = 0;

		Tmeta meta() override { return Tmeta{TYPE_ID,0,Fname}; }

		public:
			typedef TvbusBindingState Tstate;

			sdds_struct(
				sdds_var(Tstate,state,sdds::opt::readonly)
			)

			/**
			 * @param _name name of the binding in the menu (it is a struct with its state)
			 * @param _local local struct that mirrors the remote one (same entries)
			 * @param _alias alias of the member (module, program)
			 * @param _path text path of the struct within the member ("" = its root,
			 * 		e.g. "OUT0" or "SYSTEM/NETWORK")
			 * @param _linkTime sdds::TlinkTime (on change by default)
			 */
			TvbusBinding(const char* _name, TmenuHandle& _local, const char* _alias, const char* _path,
					dtypes::uint8 _linkTime = sdds::TlinkTime::ON_CHANGE)
				: Fname(_name), Flocal(&_local), Falias(_alias), Fpath(_path), FlinkTime(_linkTime)
			{
			}

			TmenuHandle* local(){ return Flocal; }
			const char* alias(){ return Falias; }
			const char* path(){ return Fpath; }
			dtypes::uint8 linkTime(){ return FlinkTime; }
			bool active(){ return state == Tstate::e::active; }
	};

}

#endif
