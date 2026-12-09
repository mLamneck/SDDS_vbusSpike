/*
 * Host side of a PC on the 485 bus (CLIENTS.md step 7c), shared by the programs that
 * open the bus (busHost on the console, SDDSpace): CONNECTION (device, reconnect,
 * state), STATS (counters of the bus spike, once per second), SETTINGS (ParamSave of a
 * subtree into a file). Each is a subtree the program adds to its own tree.
 *
 * The bus spike is reached through TbusIf (TbusAdapter<Tbus>), so the trees do not
 * depend on the kind of port (D2XX or serial).
 *
 * PC only (std::string, files, threads of the serial spike); not for the controllers.
 */
#ifndef UBUSHOST_H
#define UBUSHOST_H

#include "uTypedef.h"
#include "uParamSave.h"
#include "uVbusSerial.h"

#include <string>
#include <fstream>
#include <iterator>
#include <string.h>
#include <atomic>
#include <chrono>
#ifndef _WIN32
	#include <dirent.h>
#endif

namespace vbusSpike{ namespace host{

	/**
	 * serial port of a USB device whose name contains _description (spaces as '_'),
	 * e.g. "MPIC VBUS Connector" -> /dev/serial/by-id/usb-MPIC_MPIC_VBUS_Connector_..._port0
	 * (Linux, ftdi_sio); "" if there is none (and always on Windows). The link stays
	 * the same when the device comes back as another ttyUSBn.
	 */
	inline std::string findSerialByDescription(const char* _description, const char* _dir = "/dev/serial/by-id"){
		std::string found;
#ifndef _WIN32
		std::string want(_description);
		for (auto& c : want)
			if (c == ' ')
				c = '_';
		if (want.empty())
			return found;
		DIR* d = opendir(_dir);
		if (!d)
			return found;
		while (dirent* e = readdir(d)){
			std::string name = e->d_name;
			if (name.find(want) != std::string::npos){
				found = std::string(_dir) + "/" + name;
				break;
			}
		}
		closedir(d);
#else
		(void)_description;
		(void)_dir;
#endif
		return found;
	}

	/** snapshot of the counters of the bus spike (scheduler thread) */
	struct Tcounters{
		dtypes::uint32 rxFrames = 0;
		dtypes::uint32 txFrames = 0;
		dtypes::uint32 frameErrors = 0;
		dtypes::uint32 acks = 0;
		dtypes::uint32 overruns = 0;
		dtypes::uint32 txErrors = 0;
		dtypes::uint32 notConnected = 0;
		dtypes::uint32 noAddress = 0;
		dtypes::uint32 reopens = 0;
		dtypes::uint32 probeFails = 0;
	};

	/** what the tree needs from the bus spike */
	class TbusIf{
		public:
			/** open _device; the port really opened is portName() afterwards */
			virtual bool open(const char* _device) = 0;
			virtual const char* portName() = 0;
			virtual void close() = 0;
			virtual bool isOpen() = 0;
			virtual bool isConnected() = 0;
			virtual const char* lastError() = 0;
			virtual dtypes::uint8 address() = 0;
			virtual Tcounters counters() = 0;
	};

	/**
	 * @tparam serialByDescription true: a serial spike that also takes a D2XX
	 * 		description (fallback on Linux): it opens the port found by
	 * 		findSerialByDescription
	 */
	template <class Tbus, bool serialByDescription = false>
	class TbusAdapter : public TbusIf{
			Tbus& Fbus;
			std::string Fport;
			std::string Ferror;
		public:
			TbusAdapter(Tbus& _bus) : Fbus(_bus) {}
			bool open(const char* _device) override {
				Ferror.clear();
				Fport = _device;
				if (serialByDescription && _device[0] != '/'){
					Fport = findSerialByDescription(_device);
					if (Fport.empty()){
						Ferror = std::string("no serial port for \"") + _device + "\"";
						return false;
					}
				}
				return Fbus.open(Fport.c_str());
			}
			const char* portName() override { return Fport.c_str(); }
			void close() override { Fbus.close(); }
			bool isOpen() override { return Fbus.isOpen(); }
			bool isConnected() override { return Fbus.isConnected(); }
			const char* lastError() override { return Ferror.empty() ? Fbus.port().lastError() : Ferror.c_str(); }
			dtypes::uint8 address() override { return Fbus.net().myAddr().raw(); }
			Tcounters counters() override {
				auto& s = Fbus.stats();
				Tcounters c;
				c.rxFrames = s.frames.load();
				c.txFrames = s.txFrames.load();
				c.frameErrors = s.frameErrors.load();
				c.acks = s.acks.load();
				c.overruns = s.overruns.load();
				c.txErrors = s.txErrors.load();
				c.notConnected = s.notConnected.load();
				c.noAddress = Fbus.droppedNoAddress();
				c.reopens = s.reopens.load();
				c.probeFails = s.probeFails.load();
				return c;
			}
	};

	/** assign only on a change: no event (and no display update) for equal values */
	template <class Tvar, class Tval>
	inline void update(Tvar& _var, Tval _val){
		if (_var.Fvalue != _val)
			_var = _val;
	}

	/************************************************************************************
	 * CONNECTION: device, reconnect, state
	 ************************************************************************************/

	class Tconnection : public TmenuHandle{
			TbusIf* Fbus = nullptr;
			Ttimer FopenTimer;		//debounce: device changes (load, typing) open once
			Ttimer FstateTimer;

		public:
			sdds_enum(___,reconnect,disconnect) Taction;
			sdds_enum(closed,open,connected) Tstate;
			sdds_enum(d2xx,serial) TportKind;

			/**
			 * D2XX: device description (or a part of it); serial: port name. Linux: a
			 * description also finds the serial port of the device (ftdi_sio) when D2XX
			 * is not usable at the start
			 */
			sdds_var(Tstring,device,sdds::opt::saveval)
			sdds_var(Taction,action)
			sdds_var(Tstate,state,sdds::opt::readonly)
			sdds_var(TportKind,port,sdds::opt::readonly)
			/** the port opened: D2XX description or serial port (also the one found for a description) */
			sdds_var(Tstring,path,sdds::opt::readonly)
			sdds_var(Tuint8,address,sdds::opt::readonly|sdds::opt::showHex)
			sdds_var(Tstring,error,sdds::opt::readonly)

			Tconnection(){
				device = "MPIC VBUS Connector";

				on(device){
					sdds_ref(Tconnection)->FopenTimer.start(200);
				};

				on(action){
					auto self = sdds_ref(Tconnection);
					if (self->action == Taction::e::reconnect)
						self->FopenTimer.start(1);
					else if (self->action == Taction::e::disconnect){
						self->FopenTimer.stop();
						if (self->Fbus)
							self->Fbus->close();
					}
					if (self->action != Taction::e::___)
						self->action = Taction::e::___;
				};

				on(FopenTimer){
					auto self = sdds_ref(Tconnection);
					if (!self->Fbus)
						return;
					self->Fbus->close();
					if (self->needsRestart()){
						//the spike is made for one kind of port when the program starts
						self->showState();
						return;
					}
					self->Fbus->open(self->device.c_str());
					self->showState();
				};

				on(FstateTimer){
					auto self = sdds_ref(Tconnection);
					self->showState();
					self->FstateTimer.start(1000);
				};
			}

			/** paths ("/dev/...", also links like /tmp/vbusDevice) and "COMn" are serial ports, everything else a D2XX description */
			static TportKind::e portKind(const char* _device){
				if (_device[0] == '/')
					return TportKind::e::serial;
				if (strncmp(_device,"COM",3) == 0 && _device[3] >= '0' && _device[3] <= '9')
					return TportKind::e::serial;
				return TportKind::e::d2xx;
			}

			/** a serial port name with a D2XX spike: only a restart can change the kind */
			bool needsRestart(){
				return portKind(device.c_str()) == TportKind::e::serial && port.Fvalue == TportKind::e::d2xx;
			}

			/** start: open with the device set by then (settings, command line) */
			void attach(TbusIf* _bus, TportKind::e _port){
				Fbus = _bus;
				port = _port;
				FopenTimer.start(200);
				FstateTimer.start(1000);
			}

			void showState(){
				if (!Fbus)
					return;
				Tstate::e st = Fbus->isConnected() ? Tstate::e::connected
					: Fbus->isOpen() ? Tstate::e::open : Tstate::e::closed;
				update(state,st);
				update(address,Fbus->address());
				const char* err = needsRestart() ? "serial port with D2XX: restart the program"
					: Fbus->isOpen() ? "" : Fbus->lastError();
				if (strcmp(error.c_str(),err) != 0)
					error = err;
				if (strcmp(path.c_str(),Fbus->portName()) != 0)
					path = Fbus->portName();
			}
	};

	/************************************************************************************
	 * STATS: counters of the bus spike, once per second
	 ************************************************************************************/

	/**
	 * messages per second from two counters (totals), measured over the real time
	 * between two calls
	 */
	class Trate{
			dtypes::uint32 Flast = 0;
			std::chrono::steady_clock::time_point Ftime = std::chrono::steady_clock::now();
		public:
			dtypes::uint32 next(dtypes::uint32 _total){
				auto now = std::chrono::steady_clock::now();
				auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now - Ftime).count();
				dtypes::uint32 diff = _total - Flast;
				Flast = _total;
				Ftime = now;
				if (ms <= 0)
					return 0;
				return static_cast<dtypes::uint32>((static_cast<long long>(diff) * 1000 + ms/2) / ms);
			}
	};

	class Tstats : public TmenuHandle{
			TbusIf* Fbus = nullptr;
			const std::atomic<dtypes::uint32>* FudpRx = nullptr;
			const std::atomic<dtypes::uint32>* FudpTx = nullptr;
			Ttimer Ftimer;
			Trate Frx485, Ftx485, FrxUdp, FtxUdp;
		public:
			/** messages per second: on the 485 bus (rx: all the USB module passes on) and over UDP */
			sdds_var(Tuint32,rx485,sdds::opt::readonly)
			sdds_var(Tuint32,tx485,sdds::opt::readonly)
			sdds_var(Tuint32,rxUdp,sdds::opt::readonly)
			sdds_var(Tuint32,txUdp,sdds::opt::readonly)
			/** totals on the 485 bus since the start */
			sdds_var(Tuint32,rxFrames,sdds::opt::readonly)
			sdds_var(Tuint32,txFrames,sdds::opt::readonly)
			sdds_var(Tuint32,frameErrors,sdds::opt::readonly)
			sdds_var(Tuint32,acks,sdds::opt::readonly)
			sdds_var(Tuint32,overruns,sdds::opt::readonly)
			sdds_var(Tuint32,txErrors,sdds::opt::readonly)
			sdds_var(Tuint32,notConnected,sdds::opt::readonly)
			sdds_var(Tuint32,noAddress,sdds::opt::readonly)
			sdds_var(Tuint32,reopens,sdds::opt::readonly)
			sdds_var(Tuint32,probeFails,sdds::opt::readonly)

			Tstats(){
				on(Ftimer){
					auto self = sdds_ref(Tstats);
					self->refresh();
					self->Ftimer.start(1000);
				};
			}

			void attach(TbusIf* _bus){
				Fbus = _bus;
				Ftimer.start(1000);
			}

			/** counters of the UDP stream (received, sent datagrams) */
			void attachUdp(const std::atomic<dtypes::uint32>& _rx, const std::atomic<dtypes::uint32>& _tx){
				FudpRx = &_rx;
				FudpTx = &_tx;
			}

			void refresh(){
				if (FudpRx && FudpTx){
					update(rxUdp,FrxUdp.next(FudpRx->load()));
					update(txUdp,FtxUdp.next(FudpTx->load()));
				}
				if (!Fbus)
					return;
				auto c = Fbus->counters();
				update(rx485,Frx485.next(c.rxFrames));
				update(tx485,Ftx485.next(c.txFrames));
				update(rxFrames,c.rxFrames);
				update(txFrames,c.txFrames);
				update(frameErrors,c.frameErrors);
				update(acks,c.acks);
				update(overruns,c.overruns);
				update(txErrors,c.txErrors);
				update(notConnected,c.notConnected);
				update(noAddress,c.noAddress);
				update(reopens,c.reopens);
				update(probeFails,c.probeFails);
			}
	};

	/************************************************************************************
	 * SETTINGS: ParamSave of one subtree into a file
	 ************************************************************************************/

	/** ParamSave stream on a file (binary, read and written as a whole) */
	class TsettingsFile : public sdds::paramSave::TstringStream{
			std::string Fname;
		public:
			TsettingsFile(const std::string& _name) : Fname(_name) {}

			bool flush() override {
				std::ofstream f(Fname,std::ios::binary | std::ios::trunc);
				f.write(Fbuffer.c_str(),static_cast<std::streamsize>(Fbuffer.length()));
				return f.good();
			}

			void initRead() override {
				std::ifstream f(Fname,std::ios::binary);
				Fbuffer.assign(std::istreambuf_iterator<char>(f),std::istreambuf_iterator<char>());
			}

			bool exists(){
				std::ifstream f(Fname,std::ios::binary);
				return f.good();
			}
	};

	/**
	 * load/save like SYSTEM/PARAM (TparamSaveMenu), but only for a given subtree and
	 * into a file of our choice: TparamSaveMenu saves from the root, which here holds
	 * the mirrors of the modules (with their saveval flags, and changing with the bus).
	 */
	class Tsettings : public TmenuHandle{
			TmenuHandle* Ftree = nullptr;
		public:
			typedef TenLoadSave::e Taction;
			sdds_var(TenLoadSave,action)
			sdds_var(TparamError,error,sdds::opt::readonly)
			sdds_var(Tuint16,size,sdds::opt::readonly)
			sdds_var(Tstring,file,sdds::opt::readonly)

			Tsettings(){
				on(action){
					auto self = sdds_ref(Tsettings);
					if (self->action == Taction::load)
						self->load();
					else if (self->action == Taction::save)
						self->save();
					if (self->action != Taction::___)
						self->action = Taction::___;
				};
			}

			void setup(TmenuHandle& _tree, const std::string& _file){
				Ftree = &_tree;
				file = _file.c_str();
			}

			/** false: no file yet (nothing loaded, no error) or loading failed */
			bool load(){
				if (!Ftree)
					return false;
				TsettingsFile f(file.c_str());
				if (!f.exists()){
					error = TparamError::e::___;
					size = 0;
					return false;
				}
				sdds::paramSave::TparamStreamer ps;
				bool ok = ps.load(Ftree,&f);
				error = ps.error();
				size = f.high();
				return ok;
			}

			bool save(){
				if (!Ftree)
					return false;
				TsettingsFile f(file.c_str());
				sdds::paramSave::TparamStreamer ps;
				bool ok = ps.save(Ftree,&f);
				error = ps.error();
				size = f.high();
				return ok;
			}
	};

	/************************************************************************************
	 * choice of the port at the start
	 ************************************************************************************/

	/** how to open a device: the kind of spike and whether a description means a serial port */
	struct TportChoice{
		Tconnection::TportKind::e kind = Tconnection::TportKind::e::d2xx;
		/** serial spike opening the port found for a D2XX description (findSerialByDescription) */
		bool byDescription = false;
		/** why D2XX was not taken (empty: not tried or taken) */
		std::string d2xxError;
	};

	/**
	 * the kind of port for _device: paths ("/dev/...") and "COMn" are serial ports, others D2XX
	 * descriptions. Linux: D2XX needs libftd2xx and the device free of ftdi_sio; if it
	 * cannot be opened, but the device is there as a serial port, that is taken (same
	 * description). Opens and closes the D2XX device for the test.
	 */
	inline TportChoice choosePort(const char* _device){
		TportChoice c;
		c.kind = Tconnection::portKind(_device);
		if (c.kind == Tconnection::TportKind::e::d2xx && !findSerialByDescription(_device).empty()){
			Td2xxPort test;
			if (test.open(_device))
				test.close();
			else{
				c.d2xxError = test.lastError();
				c.kind = Tconnection::TportKind::e::serial;
				c.byDescription = true;
			}
		}
		return c;
	}

}}

#endif
