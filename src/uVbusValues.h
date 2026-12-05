#ifndef UVBUSVALUES_H
#define UVBUSVALUES_H

/**
 * @file uVbusValues.h
 * @brief values of nodes on the wire, the same for server and client
 *
 * - numbers, enums: valSize bytes as they are (little endian)
 * - time: 6 bytes, unit 50 us since the epoch (inside: seconds and microseconds)
 * - structs and arrays (strings): the word 1 in place of the value
 */

#include "uTypedef.h"

namespace vbusSpike{
namespace values{

	constexpr int TIME_SIZE = 6;

	/** write the value of _d; false: no space left (nothing written) */
	template <class TprotStream>
	bool write(TprotStream& _ps, Tdescr* _d){
		auto typeId = _d->typeId();
		if (typeId >= sdds::typeIds::first_compose_type)
			return _ps.writeWord(1);
		if (typeId == sdds::typeIds::time){
			if (_ps.spaceAvailableForWrite() < TIME_SIZE) return false;
			auto t = static_cast<const dtypes::TdateTime*>(_d->pValue());		//the value of a time node
			dtypes::int64 protTime = static_cast<dtypes::int64>(t->tv_sec) * 20000 + t->tv_usec/50;
			_ps.writeBytesNoCheck(&protTime,TIME_SIZE);
			return true;
		}
		return _ps.writeBytes(_d->pValue(),_d->valSize(),true) > 0;
	}

	/**
	 * read a value into _d; structs and arrays are skipped (word), readonly nodes too
	 * if _skipReadonly (a server: the other side must not change them; a client takes
	 * them, they are values of the other side). false: the message ends.
	 */
	template <bool _skipReadonly, class TprotStream>
	bool read(TprotStream& _ps, Tdescr* _d){
		auto typeId = _d->typeId();
		if (typeId >= sdds::typeIds::first_compose_type)
			return _ps.readOfs(2);
		bool skip = _skipReadonly && _d->option().readonly();
		if (typeId == sdds::typeIds::time){
			if (skip) return _ps.readOfs(TIME_SIZE);
			dtypes::uint64 ticks = 0;
			if (!_ps.readBytes(&ticks,TIME_SIZE)) return false;
			auto t = static_cast<dtypes::TdateTime*>(_d->pValue());
			t->tv_sec = static_cast<decltype(t->tv_sec)>(ticks/20000);
			t->tv_usec = static_cast<decltype(t->tv_usec)>((ticks%20000)*50);		//50 us units -> us
			return true;
		}
		auto valSize = _d->valSize();
		if (skip) return _ps.readOfs(valSize);
		return _ps.readBytes(_d->pValue(),valSize) > 0;
	}

}
}

#endif
