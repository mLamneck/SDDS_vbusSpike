#ifndef UVBUSSERIAL_H
#define UVBUSSERIAL_H

/**
 * @file uVbusSerial.h
 * @brief vBus on the 485 bus from a PC (CLIENTS.md step 7c). PC only.
 *
 * The PC talks to the USB module (FTDI) with com7 frames at 921600 baud; the module
 * puts them on the bus and passes the frames of the bus to the PC. Two ways to reach
 * the FTDI chip, same stream:
 *
 *   TvbusSpikeSerial spike(root,"myApp");     // serial port (Linux ftdi_sio, Windows VCP)
 *   spike.open("/dev/ttyUSB0");               // "COM5" on Windows
 *
 *   TvbusSpikeD2xx spike(root,"myApp");       // FTDI D2XX library, loaded at run time
 *   spike.open("MPIC VBUS Connector");        // device description (or a part of it)
 *
 * The PC gets its bus address by DHCP like a module (Tdhcp); the alias names it in the
 * dhcp request and in the keepalives; after getting its address from a module it asks
 * everybody once for a keepalive (Tdhcp<..,true>). Every time the stream gets connected (USB module
 * answered the probe, also after a loss) dhcp starts again without an address. A client part (vbusSpike::TvbusClient) works as on
 * UDP, e.g. with a mirror of all modules:
 *
 *   typedef vbusSpike::TvbusClient<Tvbus485ProtStream,32,32> TbusClient;
 *   TvbusSpikeSerialT<vbusSpike::TserialPort,TbusClient> bus(root,"myApp");
 *   root.addDescr(bus.client().mirror("bus"));
 *
 * A lost device (unplugged) is opened again every REOPEN_TIME ms with the same
 * parameters.
 */

#ifdef _WIN32
	#ifndef NOMINMAX
		#define NOMINMAX
	#endif
	#ifndef WIN32_LEAN_AND_MEAN
		#define WIN32_LEAN_AND_MEAN		//no winsock.h: uVbusUdp.h needs winsock2.h
	#endif
	#include <windows.h>
#else
	#include <fcntl.h>
	#include <unistd.h>
	#include <termios.h>
	#include <poll.h>
	#include <sys/ioctl.h>
	#include <dlfcn.h>
	#ifdef __linux__
		#include <linux/serial.h>
	#endif
#endif

#include <string.h>
#include <stdint.h>
#include <string>
#include <thread>
#include <atomic>
#include <mutex>
#include <chrono>

#include "uVbusSpike.h"

namespace vbusSpike{

	/************************************************************************************
	 * serial port
	 ************************************************************************************/

	/**
	 * @brief serial port, raw 8N1 without flow control (POSIX termios / Win32)
	 *
	 * read() waits for at least one byte (or the timeout), so a receiver thread does not
	 * poll. Reading and writing from two threads at the same time is allowed (Windows:
	 * overlapped I/O, otherwise a pending read would block the write).
	 */
	class TserialPort{
#ifdef _WIN32
			HANDLE Fh = INVALID_HANDLE_VALUE;
			HANDLE FrxEvent = nullptr;
			HANDLE FtxEvent = nullptr;
#else
			int Ffd = -1;
#endif
			std::string Fname;
			int Fbaud = 921600;
			int FreadTimeout = 100;
			std::string FlastError;

			void setError(const char* _what){
				FlastError = Fname + ": " + _what;
#ifdef _WIN32
				FlastError += " (error " + std::to_string(GetLastError()) + ")";
#else
				FlastError += std::string(" (") + strerror(errno) + ")";
#endif
			}

#ifndef _WIN32
			static speed_t toSpeed(int _baud){
				switch (_baud){
					case 9600: return B9600;
					case 19200: return B19200;
					case 38400: return B38400;
					case 57600: return B57600;
					case 115200: return B115200;
					case 230400: return B230400;
	#ifdef B460800
					case 460800: return B460800;
	#endif
	#ifdef B921600
					case 921600: return B921600;
	#endif
					default: return B0;
				}
			}

			/** raw mode, baud rate, low latency (ftdi_sio: latency timer 1 ms) */
			bool configure(){
				termios t;
				if (tcgetattr(Ffd,&t) != 0){
					setError("tcgetattr");
					return false;
				}
				cfmakeraw(&t);
				t.c_cflag |= CLOCAL | CREAD;
				t.c_cflag &= ~(CSTOPB | PARENB | CRTSCTS);
				t.c_cc[VMIN] = 0;
				t.c_cc[VTIME] = 0;
				speed_t s = toSpeed(Fbaud);
				if (s == B0){
					errno = EINVAL;
					setError("baud rate");
					return false;
				}
				cfsetispeed(&t,s);
				cfsetospeed(&t,s);
				if (tcsetattr(Ffd,TCSANOW,&t) != 0){
					setError("tcsetattr");
					return false;
				}
	#ifdef __linux__
				serial_struct ss;
				if (ioctl(Ffd,TIOCGSERIAL,&ss) == 0){		//not on a pty: no problem
					ss.flags |= ASYNC_LOW_LATENCY;
					ioctl(Ffd,TIOCSSERIAL,&ss);
				}
	#endif
				tcflush(Ffd,TCIOFLUSH);
				return true;
			}
#endif

		public:
			~TserialPort(){ close(); }

			/**
			 * @param _name device: "/dev/ttyUSB0", "COM5"
			 * @param _baud baud rate (USB module: 921600)
			 * @param _readTimeout read() returns 0 after this time without data
			 */
			bool open(const char* _name, int _baud = 921600, int _readTimeout = 100){
				close();
				Fname = _name ? _name : "";
				Fbaud = _baud;
				FreadTimeout = _readTimeout;
				return reopen();
			}

			/** open again with the parameters of the last open() */
			bool reopen(){
				close();
				FlastError.clear();
#ifdef _WIN32
				std::string path = Fname.compare(0,4,"\\\\.\\") == 0 ? Fname : "\\\\.\\" + Fname;
				Fh = CreateFileA(path.c_str(),GENERIC_READ | GENERIC_WRITE,0,nullptr,
					OPEN_EXISTING,FILE_FLAG_OVERLAPPED,nullptr);
				if (Fh == INVALID_HANDLE_VALUE){
					setError("open");
					return false;
				}
				DCB dcb;
				memset(&dcb,0,sizeof(dcb));
				dcb.DCBlength = sizeof(dcb);
				if (!GetCommState(Fh,&dcb)){
					setError("GetCommState");
					close();
					return false;
				}
				dcb.BaudRate = static_cast<DWORD>(Fbaud);
				dcb.ByteSize = 8;
				dcb.Parity = NOPARITY;
				dcb.StopBits = ONESTOPBIT;
				dcb.fBinary = TRUE;
				dcb.fParity = FALSE;
				dcb.fOutxCtsFlow = FALSE;
				dcb.fOutxDsrFlow = FALSE;
				dcb.fDtrControl = DTR_CONTROL_ENABLE;
				dcb.fRtsControl = RTS_CONTROL_ENABLE;
				dcb.fDsrSensitivity = FALSE;
				dcb.fOutX = FALSE;
				dcb.fInX = FALSE;
				dcb.fNull = FALSE;
				dcb.fAbortOnError = FALSE;
				if (!SetCommState(Fh,&dcb)){
					setError("SetCommState");
					close();
					return false;
				}
				//ReadFile returns as soon as one byte is there, or after FreadTimeout
				COMMTIMEOUTS to;
				memset(&to,0,sizeof(to));
				to.ReadIntervalTimeout = MAXDWORD;
				to.ReadTotalTimeoutMultiplier = MAXDWORD;
				to.ReadTotalTimeoutConstant = static_cast<DWORD>(FreadTimeout);
				if (!SetCommTimeouts(Fh,&to)){
					setError("SetCommTimeouts");
					close();
					return false;
				}
				PurgeComm(Fh,PURGE_RXCLEAR | PURGE_TXCLEAR);
				FrxEvent = CreateEventA(nullptr,TRUE,FALSE,nullptr);
				FtxEvent = CreateEventA(nullptr,TRUE,FALSE,nullptr);
				return true;
#else
				Ffd = ::open(Fname.c_str(),O_RDWR | O_NOCTTY | O_NONBLOCK);
				if (Ffd < 0){
					setError("open");
					return false;
				}
				if (!configure()){
					close();
					return false;
				}
				return true;
#endif
			}

#ifndef _WIN32
			/** use an open file descriptor (test: one side of a pty) */
			bool openFd(int _fd, int _readTimeout = 100){
				close();
				Fname = "fd";
				FreadTimeout = _readTimeout;
				Ffd = _fd;
				fcntl(Ffd,F_SETFL,fcntl(Ffd,F_GETFL,0) | O_NONBLOCK);
				if (!configure()){
					close();
					return false;
				}
				return true;
			}
#endif

			void close(){
#ifdef _WIN32
				if (Fh != INVALID_HANDLE_VALUE){
					CloseHandle(Fh);
					Fh = INVALID_HANDLE_VALUE;
				}
				if (FrxEvent){
					CloseHandle(FrxEvent);
					FrxEvent = nullptr;
				}
				if (FtxEvent){
					CloseHandle(FtxEvent);
					FtxEvent = nullptr;
				}
#else
				if (Ffd >= 0){
					::close(Ffd);
					Ffd = -1;
				}
#endif
			}

			bool isOpen(){
#ifdef _WIN32
				return Fh != INVALID_HANDLE_VALUE;
#else
				return Ffd >= 0;
#endif
			}

			const char* name(){ return Fname.c_str(); }
			const char* lastError(){ return FlastError.c_str(); }

			/** read() with another timeout (probe) */
			int readFor(dtypes::uint8* _buf, int _size, int _timeout){
				int t = FreadTimeout;
				FreadTimeout = _timeout;
#ifdef _WIN32
				COMMTIMEOUTS to;
				memset(&to,0,sizeof(to));
				to.ReadIntervalTimeout = MAXDWORD;
				to.ReadTotalTimeoutMultiplier = MAXDWORD;
				to.ReadTotalTimeoutConstant = static_cast<DWORD>(_timeout);
				SetCommTimeouts(Fh,&to);
#endif
				int n = read(_buf,_size);
				FreadTimeout = t;
#ifdef _WIN32
				to.ReadTotalTimeoutConstant = static_cast<DWORD>(t);
				SetCommTimeouts(Fh,&to);
#endif
				return n;
			}

			/** @return bytes read, 0 after the read timeout, -1 if the device is lost */
			int read(dtypes::uint8* _buf, int _size){
				if (!isOpen())
					return -1;
#ifdef _WIN32
				OVERLAPPED ov;
				memset(&ov,0,sizeof(ov));
				ov.hEvent = FrxEvent;
				DWORD n = 0;
				if (!ReadFile(Fh,_buf,static_cast<DWORD>(_size),&n,&ov)){
					if (GetLastError() != ERROR_IO_PENDING){
						setError("read");
						return -1;
					}
					if (!GetOverlappedResult(Fh,&ov,&n,TRUE)){
						setError("read");
						return -1;
					}
				}
				return static_cast<int>(n);
#else
				pollfd p;
				p.fd = Ffd;
				p.events = POLLIN;
				p.revents = 0;
				int r = poll(&p,1,FreadTimeout);
				if (r < 0){
					if (errno == EINTR)
						return 0;
					setError("poll");
					return -1;
				}
				if (r == 0)
					return 0;
				if (p.revents & (POLLERR | POLLNVAL)){
					errno = EIO;
					setError("poll");
					return -1;
				}
				ssize_t n = ::read(Ffd,_buf,static_cast<size_t>(_size));
				if (n > 0)
					return static_cast<int>(n);
				if (n < 0 && (errno == EAGAIN || errno == EINTR))
					return 0;
				//0 bytes although readable: the other side is gone (USB device unplugged, pty closed)
				if (n == 0)
					errno = EIO;
				setError("read");
				return -1;
#endif
			}

			/** write all bytes (waits until the driver took them) */
			bool write(const dtypes::uint8* _buf, int _size){
				if (!isOpen())
					return false;
#ifdef _WIN32
				OVERLAPPED ov;
				memset(&ov,0,sizeof(ov));
				ov.hEvent = FtxEvent;
				DWORD n = 0;
				if (!WriteFile(Fh,_buf,static_cast<DWORD>(_size),&n,&ov)){
					if (GetLastError() != ERROR_IO_PENDING){
						setError("write");
						return false;
					}
					if (!GetOverlappedResult(Fh,&ov,&n,TRUE)){
						setError("write");
						return false;
					}
				}
				return n == static_cast<DWORD>(_size);
#else
				int done = 0;
				int tries = 0;
				while (done < _size){
					ssize_t n = ::write(Ffd,_buf + done,static_cast<size_t>(_size - done));
					if (n > 0){
						done += static_cast<int>(n);
						continue;
					}
					if (n < 0 && (errno == EAGAIN || errno == EINTR) && ++tries < 100){
						pollfd p;
						p.fd = Ffd;
						p.events = POLLOUT;
						p.revents = 0;
						poll(&p,1,10);
						continue;
					}
					setError("write");
					return false;
				}
				return true;
#endif
			}
	};

	/************************************************************************************
	 * FTDI D2XX
	 ************************************************************************************/

	/**
	 * @brief the FTDI D2XX library (ftd2xx.dll, libftd2xx.so), loaded at run time: no
	 * SDK needed to build, and a program without the library still runs (open() fails).
	 *
	 * Types as in ftd2xx.h: DWORD and ULONG are 32 bit on Windows; output parameters
	 * are passed as zeroed 64 bit values, so a library with 64 bit DWORDs works as well
	 * (little endian).
	 */
	class Td2xxLib{
		public:
			typedef void* FT_HANDLE;
			typedef dtypes::uint32 FT_STATUS;		//only compared with FT_OK
			typedef dtypes::uint32 DWORD32;
#ifdef _WIN32
	#define VBUS_D2XX_API __stdcall
#else
	#define VBUS_D2XX_API
#endif
			typedef FT_STATUS (VBUS_D2XX_API *Topen)(int, FT_HANDLE*);
			typedef FT_STATUS (VBUS_D2XX_API *TopenEx)(void*, DWORD32, FT_HANDLE*);
			typedef FT_STATUS (VBUS_D2XX_API *TlistDevices)(void*, void*, DWORD32);
			typedef FT_STATUS (VBUS_D2XX_API *Tclose)(FT_HANDLE);
			typedef FT_STATUS (VBUS_D2XX_API *TresetDevice)(FT_HANDLE);
			typedef FT_STATUS (VBUS_D2XX_API *TsetBaudRate)(FT_HANDLE, DWORD32);
			typedef FT_STATUS (VBUS_D2XX_API *TsetDataCharacteristics)(FT_HANDLE, dtypes::uint8, dtypes::uint8, dtypes::uint8);
			typedef FT_STATUS (VBUS_D2XX_API *TsetFlowControl)(FT_HANDLE, dtypes::uint16, dtypes::uint8, dtypes::uint8);
			typedef FT_STATUS (VBUS_D2XX_API *TsetLatencyTimer)(FT_HANDLE, dtypes::uint8);
			typedef FT_STATUS (VBUS_D2XX_API *TsetTimeouts)(FT_HANDLE, DWORD32, DWORD32);
			typedef FT_STATUS (VBUS_D2XX_API *Tpurge)(FT_HANDLE, DWORD32);
			typedef FT_STATUS (VBUS_D2XX_API *Tread)(FT_HANDLE, void*, DWORD32, void*);
			typedef FT_STATUS (VBUS_D2XX_API *Twrite)(FT_HANDLE, const void*, DWORD32, void*);
			typedef FT_STATUS (VBUS_D2XX_API *TgetQueueStatus)(FT_HANDLE, void*);
			typedef FT_STATUS (VBUS_D2XX_API *TsetEventNotification)(FT_HANDLE, DWORD32, void*);
#undef VBUS_D2XX_API

			static constexpr FT_STATUS FT_OK = 0;
			static constexpr FT_STATUS FT_DEVICE_NOT_OPENED = 3;
			static constexpr DWORD32 FT_OPEN_BY_SERIAL_NUMBER = 1;
			static constexpr DWORD32 FT_OPEN_BY_DESCRIPTION = 2;
			static constexpr DWORD32 FT_LIST_NUMBER_ONLY = 0x80000000;
			static constexpr DWORD32 FT_LIST_BY_INDEX = 0x40000000;
			static constexpr DWORD32 FT_PURGE_RX = 1;
			static constexpr DWORD32 FT_PURGE_TX = 2;
			static constexpr DWORD32 FT_EVENT_RXCHAR = 1;

			Topen open = nullptr;
			TopenEx openEx = nullptr;
			TlistDevices listDevices = nullptr;
			Tclose close = nullptr;
			TresetDevice resetDevice = nullptr;
			TsetBaudRate setBaudRate = nullptr;
			TsetDataCharacteristics setDataCharacteristics = nullptr;
			TsetFlowControl setFlowControl = nullptr;
			TsetLatencyTimer setLatencyTimer = nullptr;
			TsetTimeouts setTimeouts = nullptr;
			Tpurge purge = nullptr;
			Tread read = nullptr;
			Twrite write = nullptr;
			TgetQueueStatus getQueueStatus = nullptr;
			TsetEventNotification setEventNotification = nullptr;	//bound on Windows only

			/** e.g. "FT_DEVICE_NOT_OPENED (3)": the name from the FT_STATUS enum in ftd2xx.h */
			static std::string statusText(FT_STATUS _s){
				static const char* const names[] = {
					"FT_OK", "FT_INVALID_HANDLE", "FT_DEVICE_NOT_FOUND", "FT_DEVICE_NOT_OPENED",
					"FT_IO_ERROR", "FT_INSUFFICIENT_RESOURCES", "FT_INVALID_PARAMETER",
					"FT_INVALID_BAUD_RATE", "FT_DEVICE_NOT_OPENED_FOR_ERASE",
					"FT_DEVICE_NOT_OPENED_FOR_WRITE", "FT_FAILED_TO_WRITE_DEVICE",
					"FT_EEPROM_READ_FAILED", "FT_EEPROM_WRITE_FAILED", "FT_EEPROM_ERASE_FAILED",
					"FT_EEPROM_NOT_PRESENT", "FT_EEPROM_NOT_PROGRAMMED", "FT_INVALID_ARGS",
					"FT_NOT_SUPPORTED", "FT_OTHER_ERROR", "FT_DEVICE_LIST_NOT_READY"
				};
				const char* name = _s < sizeof(names)/sizeof(names[0]) ? names[_s] : "unknown status";
				return std::string(name) + " (" + std::to_string(_s) + ")";
			}

			/** the library, loaded on first use; nullptr if it is not there */
			static Td2xxLib* get(){
				static Td2xxLib lib;
				static bool loaded = lib.load();
				return loaded ? &lib : nullptr;
			}

		private:
#ifdef _WIN32
			HMODULE Fh = nullptr;
			void* sym(const char* _name){ return reinterpret_cast<void*>(GetProcAddress(Fh,_name)); }
#else
			void* Fh = nullptr;
			void* sym(const char* _name){ return dlsym(Fh,_name); }
#endif
			template <class T>
			bool bind(T& _f, const char* _name){
				void* p = sym(_name);
				memcpy(&_f,&p,sizeof(_f));		//object pointer -> function pointer without a cast warning
				return p != nullptr;
			}

			bool load(){
#ifdef _WIN32
				Fh = LoadLibraryA("ftd2xx.dll");
#else
				Fh = dlopen("libftd2xx.so",RTLD_NOW);
				if (!Fh)
					Fh = dlopen("libftd2xx.so.1",RTLD_NOW);
#endif
				if (!Fh)
					return false;
				bool ok = true;
				ok &= bind(open,"FT_Open");
				ok &= bind(openEx,"FT_OpenEx");
				ok &= bind(listDevices,"FT_ListDevices");
				ok &= bind(close,"FT_Close");
				ok &= bind(resetDevice,"FT_ResetDevice");
				ok &= bind(setBaudRate,"FT_SetBaudRate");
				ok &= bind(setDataCharacteristics,"FT_SetDataCharacteristics");
				ok &= bind(setFlowControl,"FT_SetFlowControl");
				ok &= bind(setLatencyTimer,"FT_SetLatencyTimer");
				ok &= bind(setTimeouts,"FT_SetTimeouts");
				ok &= bind(purge,"FT_Purge");
				ok &= bind(read,"FT_Read");
				ok &= bind(write,"FT_Write");
				ok &= bind(getQueueStatus,"FT_GetQueueStatus");
#ifdef _WIN32
				ok &= bind(setEventNotification,"FT_SetEventNotification");
#endif
				return ok;
			}
	};

	/**
	 * @brief FTDI device over D2XX, same interface as TserialPort.
	 *
	 * Settings as in the old vUsbHost (uFTDI2xx.pas): reset, latency timer 2 ms,
	 * 921600 baud; plus 8N1 without flow control. Linux: the kernel driver ftdi_sio must
	 * not hold the device (rmmod ftdi_sio or unbind it), otherwise FT_Open fails.
	 *
	 * Windows: read() never blocks in FT_Read. With a blocking FT_Read in the receiver
	 * thread, an FT_Write of the sending thread seemed to wait until that FT_Read
	 * returned (up to its timeout, often several times in a row; seen in a trace, the
	 * library is not documented to do so): answers of the bus came 100..750 ms late. read() waits for the event of
	 * FT_SetEventNotification (FT_EVENT_RXCHAR) instead and then reads only the bytes
	 * that are there. Linux (libftd2xx) does not have this problem: blocking FT_Read.
	 */
	class Td2xxPort{
			Td2xxLib::FT_HANDLE Fh = nullptr;
#ifdef _WIN32
			HANDLE FrxEvent = nullptr;		//auto reset, set by the library on received bytes
#endif
			std::string Fdescr;
			int Fbaud = 921600;
			int FreadTimeout = 100;
			std::string FlastError;

			bool check(Td2xxLib::FT_STATUS _s, const char* _what){
				if (_s == Td2xxLib::FT_OK)
					return true;
				FlastError = std::string("FTDI ") + _what + " failed: " + Td2xxLib::statusText(_s);
#ifndef _WIN32
				if (_s == Td2xxLib::FT_DEVICE_NOT_OPENED)
					FlastError += " - device in use, or held by the kernel driver ftdi_sio (rmmod ftdi_sio)";
#endif
				return false;
			}

			static dtypes::uint32 low32(dtypes::uint64 _v){ return static_cast<dtypes::uint32>(_v & 0xFFFFFFFFu); }

			/** device index whose description contains Fdescr, -1 if none */
			int findByDescription(Td2xxLib* _lib){
				dtypes::uint64 n = 0;
				if (_lib->listDevices(&n,nullptr,Td2xxLib::FT_LIST_NUMBER_ONLY) != Td2xxLib::FT_OK)
					return -1;
				for (dtypes::uint32 i = 0; i < low32(n); i++){
					char descr[128] = {0};
					void* idx = reinterpret_cast<void*>(static_cast<uintptr_t>(i));
					if (_lib->listDevices(idx,descr,Td2xxLib::FT_LIST_BY_INDEX | Td2xxLib::FT_OPEN_BY_DESCRIPTION) != Td2xxLib::FT_OK)
						continue;
					descr[sizeof(descr)-1] = 0;
					if (strstr(descr,Fdescr.c_str()))
						return static_cast<int>(i);
				}
				return -1;
			}

		public:
			~Td2xxPort(){ close(); }

			/**
			 * @param _description device description, e.g. "MPIC VBUS Connector": exact
			 * 		match first, else the first device whose description contains it;
			 * 		empty or nullptr: the first device
			 */
			bool open(const char* _description, int _baud = 921600, int _readTimeout = 100){
				close();
				Fdescr = _description ? _description : "";
				Fbaud = _baud;
				FreadTimeout = _readTimeout;
				return reopen();
			}

			bool reopen(){
				close();
				FlastError.clear();
				auto lib = Td2xxLib::get();
				if (!lib){
#ifdef _WIN32
					FlastError = "ftd2xx.dll not found";
#else
					FlastError = "libftd2xx.so not found";
#endif
					return false;
				}
				if (Fdescr.empty()){
					if (!check(lib->open(0,&Fh),"open")){
						Fh = nullptr;
						return false;
					}
				}
				else if (lib->openEx(const_cast<char*>(Fdescr.c_str()),Td2xxLib::FT_OPEN_BY_DESCRIPTION,&Fh) != Td2xxLib::FT_OK){
					Fh = nullptr;
					int idx = findByDescription(lib);
					if (idx < 0){
						FlastError = "no FTDI device \"" + Fdescr + "\"";
						return false;
					}
					if (!check(lib->open(idx,&Fh),"open")){
						Fh = nullptr;
						return false;
					}
				}
				bool ok = check(lib->resetDevice(Fh),"reset")
					&& check(lib->setBaudRate(Fh,static_cast<dtypes::uint32>(Fbaud)),"baud rate")
					&& check(lib->setDataCharacteristics(Fh,8,0,0),"8N1")
					&& check(lib->setFlowControl(Fh,0,0,0),"flow control")
					&& check(lib->setLatencyTimer(Fh,2),"latency timer")
					&& check(lib->setTimeouts(Fh,static_cast<dtypes::uint32>(FreadTimeout),1000),"timeouts")
					&& check(lib->purge(Fh,Td2xxLib::FT_PURGE_RX | Td2xxLib::FT_PURGE_TX),"purge");
#ifdef _WIN32
				if (ok){
					FrxEvent = CreateEventA(nullptr,FALSE,FALSE,nullptr);
					if (!FrxEvent){
						FlastError = "CreateEvent failed";
						ok = false;
					}
					else
						ok = check(lib->setEventNotification(Fh,Td2xxLib::FT_EVENT_RXCHAR,FrxEvent),"event notification");
				}
#endif
				if (!ok){
					close();
					return false;
				}
				return true;
			}

			void close(){
				if (Fh){
					auto lib = Td2xxLib::get();
					if (lib)
						lib->close(Fh);
					Fh = nullptr;
				}
#ifdef _WIN32
				//after FT_Close: the library does not set it any more
				if (FrxEvent){
					CloseHandle(FrxEvent);
					FrxEvent = nullptr;
				}
#endif
			}

			bool isOpen(){ return Fh != nullptr; }
			const char* name(){ return Fdescr.c_str(); }
			const char* lastError(){ return FlastError.c_str(); }

			/** read() with another timeout (probe) */
			int readFor(dtypes::uint8* _buf, int _size, int _timeout){
#ifdef _WIN32
				return readWait(_buf,_size,_timeout);
#else
				auto lib = Td2xxLib::get();
				if (!Fh || !lib)
					return -1;
				lib->setTimeouts(Fh,static_cast<dtypes::uint32>(_timeout),1000);
				int n = read(_buf,_size);
				lib->setTimeouts(Fh,static_cast<dtypes::uint32>(FreadTimeout),1000);
				return n;
#endif
			}

			/** @return bytes read, 0 after the read timeout, -1 if the device is lost */
			int read(dtypes::uint8* _buf, int _size){
				return readWait(_buf,_size,FreadTimeout);
			}

		private:
			/**
			 * Windows: wait up to _timeout ms for the receive event, read what is there
			 * (FT_Read returns at once). Linux: FT_Read waits for one byte up to the read
			 * timeout set with FT_SetTimeouts (_timeout unused).
			 */
			int readWait(dtypes::uint8* _buf, int _size, int _timeout){
				auto lib = Td2xxLib::get();
				if (!Fh || !lib)
					return -1;
				dtypes::uint64 avail = 0;
				if (!check(lib->getQueueStatus(Fh,&avail),"queue status"))
					return -1;
				dtypes::uint32 want = low32(avail);
#ifdef _WIN32
				if (want == 0){
					//a byte between queue status and wait leaves the event set: no byte is missed
					WaitForSingleObject(FrxEvent,static_cast<DWORD>(_timeout));
					avail = 0;
					if (!check(lib->getQueueStatus(Fh,&avail),"queue status"))
						return -1;
					want = low32(avail);
					if (want == 0)
						return 0;
				}
#else
				(void)_timeout;
				if (want == 0)
					want = 1;		//waits for one byte up to the read timeout
#endif
				if (want > static_cast<dtypes::uint32>(_size))
					want = static_cast<dtypes::uint32>(_size);
				dtypes::uint64 got = 0;
				if (!check(lib->read(Fh,_buf,want,&got),"read"))
					return -1;
				return static_cast<int>(low32(got));
			}

		public:
			bool write(const dtypes::uint8* _buf, int _size){
				auto lib = Td2xxLib::get();
				if (!Fh || !lib)
					return false;
				dtypes::uint64 n = 0;
				if (!check(lib->write(Fh,_buf,static_cast<dtypes::uint32>(_size),&n),"write"))
					return false;
				return low32(n) == static_cast<dtypes::uint32>(_size);
			}
	};

	/************************************************************************************
	 * message stream
	 ************************************************************************************/

	/**
	 * @brief messages of the bus over a byte port (TserialPort, Td2xxPort) with com7
	 * framing, with the interface the vBus spike expects from a stream (like
	 * TudpMessageStream).
	 *
	 * A receiver thread reads bytes, cuts them into com7 frames (end = byte with bit 7
	 * set), decodes them and puts them into a ring of buffers; then it signals a
	 * TisrEvent like a receive interrupt. Broken frames are counted and dropped, a
	 * single byte 0x86 (bus acknowledge) is ignored. When the device is lost, the
	 * thread opens it again every REOPEN_TIME ms.
	 *
	 * Connected: after opening, the thread sends a probe (port 0xFF, func 0x01, as the
	 * old vUsbHost in checkBusTraffic) every PROBE_REPEAT ms; the USB module answers it
	 * itself with an error (func 0xFE, err_invalidPort 0xFE). Only then the stream counts
	 * as connected (the USB module may still be starting: its bootloader reports right
	 * after plugging in): messages are passed on and sent, the owner gets the event of
	 * onOpened(). No answer within PROBE_TIME: closed, opened again later. Without the
	 * probe (setProbe(false), e.g. a direct line in a test) connected right away. Own messages that come back (if the
	 * USB module echoes them) are dropped by the spike: only it knows the own address.
	 *
	 * Sending writes the frame to the port at once: the spike never waits (back pressure
	 * on the bus is the business of the USB module).
	 */
	template <class _Tport, int _nRxBuffers = 16>
	class TserialMessageStream : public Tthread{
		public:
			static constexpr int MSG_SIZE = Tvbus485ProtStream::c_max_msg_length;
			/** com7: one stuff byte per 7 bytes, checksum, possibly one more stuff byte */
			static constexpr int FRAME_SIZE = MSG_SIZE + MSG_SIZE/7 + 3;
			static constexpr dtypes::uint8 ACK = 0x86;
			static constexpr int MIN_MSG = 5;		//ctrl, dst, src, port, func
			static constexpr int REOPEN_TIME = 1000;
			static constexpr int PROBE_TIME = 1000;
			static constexpr int PROBE_REPEAT = 30;

			struct TmessageBufferRX{
				bool containsAnswer = false;
				std::atomic<dtypes::uint16> length{0};
				dtypes::uint8 data[MSG_SIZE];
			};
			struct TmessageBufferTX{
				dtypes::uint8 data[MSG_SIZE];
			};

			/**
			 * counters for diagnosis; written by the receiver thread (receive, reopen, probe)
			 * and by the scheduler thread (send: txErrors, notConnected), read from anywhere
			 */
			struct Tstats{
				std::atomic<dtypes::uint32> frames{0};		//messages passed on (all of the bus, not only ours)
				std::atomic<dtypes::uint32> txFrames{0};	//messages written to the port
				std::atomic<dtypes::uint32> frameErrors{0};	//checksum, too short, too long
				std::atomic<dtypes::uint32> acks{0};		//single 0x86
				std::atomic<dtypes::uint32> overruns{0};	//all buffers full, message dropped
				std::atomic<dtypes::uint32> reopens{0};		//device opened again after a loss
				std::atomic<dtypes::uint32> txErrors{0};	//write failed
				std::atomic<dtypes::uint32> notConnected{0};	//not sent: not connected
				std::atomic<dtypes::uint32> probeFails{0};	//no answer to the probe
			};

		private:
			_Tport Fport;
			std::mutex FportMutex;		//open/close/write against each other
			TmessageBufferRX FrxBuffers[_nRxBuffers];
			int FrxRead = 0;		//scheduler thread only
			int FrxWrite = 0;		//receiver thread only
			TmessageBufferTX FtxBuffer;
			multask::TisrEvent FevReceived;
			Tevent* FevRx = nullptr;
			multask::TisrEvent FevOpened;		//from open() or the receiver thread
			Tevent* FevOpenedNotify = nullptr;
			std::thread Freceiver;
			std::atomic<bool> Frunning{false};
			std::atomic<bool> FwantOpen{false};
			std::atomic<bool> Fconnected{false};
			std::atomic<bool> FneedProbe{false};	//opened, probe still to do (receiver thread)
			bool Fprobe = true;
			Tstats Fstats;

			/*##################################################################################
			 # RECEIVER THREAD (std::thread Freceiver) - begin
			 #
			 # Everything from here to "RECEIVER THREAD - end" runs in the operating system
			 # thread started by open(), at the same time as the scheduler. It may block
			 # (Fport.read waits), it must not touch the scheduler except through the
			 # TisrEvents FevReceived and FevOpened (like a receive interrupt on the STM32).
			 # Shared with the scheduler thread: Fport (writes, open/close under FportMutex),
			 # FrxBuffers (handed over by the atomic length), the atomic flags and Fstats.
			 ##################################################################################*/

			/** thread function: (re)open, probe, read bytes and cut them into com7 frames */
			void receiverLoop(){
				dtypes::uint8 chunk[256];
				dtypes::uint8 frame[FRAME_SIZE];
				int frameLen = 0;
				bool tooLong = false;
				while (Frunning){
					if (!Fport.isOpen()){
						if (!FwantOpen){
							std::this_thread::sleep_for(std::chrono::milliseconds(50));
							continue;
						}
						std::this_thread::sleep_for(std::chrono::milliseconds(int(REOPEN_TIME)));
						std::lock_guard<std::mutex> lock(FportMutex);
						if (FwantOpen && !Fport.isOpen() && Fport.reopen()){
							Fstats.reopens++;
							FneedProbe = true;
						}
						frameLen = 0;
						tooLong = false;
						continue;
					}
					if (FneedProbe){
						FneedProbe = false;
						frameLen = 0;
						tooLong = false;
						if (!Fprobe || probe()){
							Fconnected = true;
							FevOpened.signal();
						}
						else{
							Fstats.probeFails++;
							std::lock_guard<std::mutex> lock(FportMutex);
							Fport.close();
						}
						continue;
					}
					int n = Fport.read(chunk,sizeof(chunk));
					if (n < 0){
						Fconnected = false;
						std::lock_guard<std::mutex> lock(FportMutex);
						Fport.close();
						continue;
					}
					for (int i = 0; i < n; i++){
						dtypes::uint8 b = chunk[i];
						if (frameLen < FRAME_SIZE)
							frame[frameLen++] = b;
						else
							tooLong = true;
						if (b & 0x80){
							if (tooLong)
								Fstats.frameErrors++;
							else
								handleFrame(frame,frameLen);
							frameLen = 0;
							tooLong = false;
						}
					}
				}
			}

			/** one com7 frame: decode, put into the next free buffer, signal FevReceived */
			void handleFrame(const dtypes::uint8* _frame, int _len){
				if (_len == 1 && _frame[0] == ACK){
					Fstats.acks++;
					return;
				}
				dtypes::uint8 plain[FRAME_SIZE];
				auto len = com7::decrypt(_frame,static_cast<dtypes::uint8>(_len),plain,sizeof(plain));
				if (len < MIN_MSG || len > MSG_SIZE){
					Fstats.frameErrors++;
					return;
				}
				auto& buf = FrxBuffers[FrxWrite];
				if (buf.length.load() != 0){
					Fstats.overruns++;
					return;
				}
				memcpy(buf.data,plain,static_cast<size_t>(len));
				buf.length.store(static_cast<dtypes::uint16>(len));		//last: hands the buffer to the scheduler
				FrxWrite = (FrxWrite + 1) % _nRxBuffers;
				Fstats.frames++;
				FevReceived.signal();
			}

			static constexpr int PROBE_LEN = 6;
			static const dtypes::uint8* probeMsg(){
				//ctrl, dst FF, src FF, port FF, func 01, one data byte
				static const dtypes::uint8 m[PROBE_LEN] = {0x00,0xFF,0xFF,0xFF,0x01,0x00};
				return m;
			}

			/** the answer of the USB module: an error 0xFE (port and source not checked) */
			static bool isProbeAnswer(const dtypes::uint8* _m, int _len){
				return _len >= 6 && _m[4] == TvbusProtocoll::func_error && _m[5] == TvbusProtocoll::err_invalidPort;
			}

			/** receiver thread: probe until the USB module answers (true) or PROBE_TIME */
			bool probe(){
				dtypes::uint8 frame[FRAME_SIZE];
				int probeFrameLen = com7::encrypt(probeMsg(),PROBE_LEN,frame,sizeof(frame));
				dtypes::uint8 rx[FRAME_SIZE];
				int rxLen = 0;
				auto start = std::chrono::steady_clock::now();
				auto lastSent = start - std::chrono::milliseconds(int(PROBE_REPEAT));
				while (Frunning && std::chrono::steady_clock::now() - start < std::chrono::milliseconds(int(PROBE_TIME))){
					if (std::chrono::steady_clock::now() - lastSent >= std::chrono::milliseconds(int(PROBE_REPEAT))){
						std::lock_guard<std::mutex> lock(FportMutex);
						if (!Fport.write(frame,probeFrameLen))
							return false;
						lastSent = std::chrono::steady_clock::now();
					}
					dtypes::uint8 chunk[64];
					int n = Fport.readFor(chunk,sizeof(chunk),PROBE_REPEAT);
					if (n < 0)
						return false;
					for (int i = 0; i < n; i++){
						if (rxLen < FRAME_SIZE)
							rx[rxLen++] = chunk[i];
						if (!(chunk[i] & 0x80))
							continue;
						dtypes::uint8 plain[FRAME_SIZE];
						int len = com7::decrypt(rx,static_cast<dtypes::uint8>(rxLen),plain,sizeof(plain));
						rxLen = 0;
						if (len > 0 && isProbeAnswer(plain,len))
							return true;
					}
				}
				return false;
			}

			/*##################################################################################
			 # RECEIVER THREAD - end
			 #
			 # Everything below runs in the scheduler thread (the main loop of uMultask, the
			 # thread that calls TtaskHandler): execute(), open()/close(), getMessage(),
			 # ackMessage(), send(), and the destructor.
			 ##################################################################################*/

			/** stops the receiver thread and waits until it has left receiverLoop */
			void stopReceiver(){
				Frunning = false;
				if (Freceiver.joinable())
					Freceiver.join();
			}

		public:
			TserialMessageStream(){
				FevReceived.setOwner(this);
				FevOpened.setOwner(this);
			}

			~TserialMessageStream(){
				stopReceiver();
			}

			void execute(Tevent* _ev) override {
				if (_ev == &FevReceived && getMessage() && FevRx)
					FevRx->signal();
				else if (_ev == &FevOpened && FevOpenedNotify)
					FevOpenedNotify->signal();
			}

			/** false: connected right after opening, without the probe (a direct line) */
			void setProbe(bool _probe){ Fprobe = _probe; }
			/** device open and the USB module answered the probe */
			bool isConnected(){ return Fconnected; }

			/** _ev is signalled (in the scheduler) whenever the stream got connected */
			void onOpened(Tevent* _ev){ FevOpenedNotify = _ev; }

			_Tport& port(){ return Fport; }
			Tstats& stats(){ return Fstats; }

			/**
			 * open the port (arguments of _Tport::open) and start receiving; if the
			 * device is not there (yet), the receiver keeps trying every REOPEN_TIME ms
			 * @return port opened right now
			 */
			template <class... Targs>
			bool open(Targs... _args){
				bool ok;
				{
					std::lock_guard<std::mutex> lock(FportMutex);
					ok = Fport.open(_args...);
					FwantOpen = true;
					Fconnected = false;
					if (ok)
						FneedProbe = true;
				}
				if (!Frunning){
					Frunning = true;
					Freceiver = std::thread(&TserialMessageStream::receiverLoop,this);
				}
				return ok;
			}

#ifndef _WIN32
			/** use an open file descriptor (TserialPort only; test: one side of a pty), no reopen */
			bool openFd(int _fd){
				bool ok;
				{
					std::lock_guard<std::mutex> lock(FportMutex);
					ok = Fport.openFd(_fd);
					FwantOpen = false;
					Fconnected = false;
					if (ok)
						FneedProbe = true;
				}
				if (!Frunning){
					Frunning = true;
					Freceiver = std::thread(&TserialMessageStream::receiverLoop,this);
				}
				return ok;
			}
#endif

			void close(){
				FwantOpen = false;
				Fconnected = false;
				stopReceiver();
				std::lock_guard<std::mutex> lock(FportMutex);
				Fport.close();
			}

			bool isOpen(){
				std::lock_guard<std::mutex> lock(FportMutex);
				return Fport.isOpen();
			}

			void begin(Tevent* _rx, Tevent* _txIdle){
				(void)_txIdle;		//sending never makes the spike wait
				FevRx = _rx;
			}

			TmessageBufferTX* getTxBuffer(){ return &FtxBuffer; }

			TmessageBufferRX* getMessage(){
				auto& buf = FrxBuffers[FrxRead];
				return buf.length.load() > 0 ? &buf : nullptr;
			}

			void ackMessage(TmessageBufferRX* _msg){
				_msg->containsAnswer = false;
				FrxRead = (FrxRead + 1) % _nRxBuffers;
				_msg->length.store(0);		//last: hands the buffer back to the receiver
			}

			void send(const dtypes::uint8* _buf, int _size){
				if (_size < 1 || _size > MSG_SIZE)
					return;
				dtypes::uint8 frame[FRAME_SIZE];
				auto len = com7::encrypt(_buf,static_cast<dtypes::uint8>(_size),frame,sizeof(frame));
				if (len <= 0)
					return;
				if (!Fconnected){
					Fstats.notConnected++;
					return;
				}
				std::lock_guard<std::mutex> lock(FportMutex);
				if (Fport.write(frame,len))
					Fstats.txFrames++;
				else
					Fstats.txErrors++;
			}
	};

	/** base from member: the stream exists before the spike base uses it */
	template <class _Tport>
	struct TserialStreamHolder{
		TserialMessageStream<_Tport> FserialStream;
	};
}

/**
 * @brief vBus spike on the 485 bus of a PC, over the USB module
 *
 * @tparam _Tport vbusSpike::TserialPort or vbusSpike::Td2xxPort
 * @tparam _Tclient client part (default none), e.g.
 * 		vbusSpike::TvbusClient<Tvbus485ProtStream,32,32>
 */
template <class _Tport, class _Tclient = vbusSpike::TnoClient<Tvbus485ProtStream>>
class TvbusSpikeSerialT : private vbusSpike::TserialStreamHolder<_Tport>,
	public TvbusSpikeBase<Tvbus485ProtStream,vbusSpike::TserialMessageStream<_Tport>,Tdhcp<Tvbus485ProtStream,true>,_Tclient>
{
	typedef vbusSpike::TserialMessageStream<_Tport> Tstream;
	typedef Tdhcp<Tvbus485ProtStream,true> Tnet;		//query after dhcp_set
	typedef TvbusSpikeBase<Tvbus485ProtStream,Tstream,Tnet,_Tclient> Tbase;
	using vbusSpike::TserialStreamHolder<_Tport>::FserialStream;
	using Tbase::Fnet;
	using Tbase::TYPE_ID;
	/** own name in SYSTEM: a firmware simulation in the same program has "NETWORK" */
	typename Tbase::Tmeta meta() override { return typename Tbase::Tmeta{TYPE_ID,0,"NETWORK_BUS"}; }

	public:
		/**
		 * @param _root tree to serve
		 * @param _alias name on the bus (dhcp request, keepalive); unique on the bus
		 */
		TvbusSpikeSerialT(TmenuHandle& _root, const char* _alias)
			: Tbase(_root,&FserialStream)
			, FevOpened(this)
		{
			Fnet.setAlias(_alias);
			FserialStream.onOpened(&FevOpened);
		}

		/**
		 * open the device (arguments of _Tport::open: TserialPort: name, baud;
		 * Td2xxPort: description, baud); keeps trying in the background if it fails
		 * @return device opened right now (else: port().lastError())
		 */
		template <class... Targs>
		bool open(Targs... _args){ return FserialStream.open(_args...); }
#ifndef _WIN32
		/** TserialPort only: an open file descriptor (test: one side of a pty) */
		bool openFd(int _fd){ return FserialStream.openFd(_fd); }
#endif
		void close(){ FserialStream.close(); }
		bool isOpen(){ return FserialStream.isOpen(); }
		/** open and the USB module answered (see TserialMessageStream) */
		bool isConnected(){ return FserialStream.isConnected(); }
		/** false: no probe after opening (a direct line without USB module, test) */
		void setProbe(bool _probe){ FserialStream.setProbe(_probe); }
		_Tport& port(){ return FserialStream.port(); }
		typename Tstream::Tstats& stats(){ return FserialStream.stats(); }
		Tnet& net(){ return Fnet; }
		/** messages not sent because the own address was not there yet */
		dtypes::uint32 droppedNoAddress(){ return FdroppedNoAddr; }
		/** own messages that came back from the bus and were dropped */
		dtypes::uint32 echoes(){ return Fechoes; }

	private:
		/** stream (re)connected: dhcp from the start, the old address may be taken by now */
		Tevent FevOpened;
		dtypes::uint32 FdroppedNoAddr = 0;
		dtypes::uint32 Fechoes = 0;

	protected:
		/**
		 * without an address (dhcp not done yet) only dhcp messages and error answers go
		 * out (a module answers a probe on port FF without an address as well): a request
		 * of the client would carry the broadcast address as source (it tries again later)
		 */
		void sendMessage(dtypes::uint8* _buf, int _size) override{
			auto func = _buf[Tvbus485ProtStream::OFS_FUNC];
			if (!Fnet.isMyAddressValid() && func > TvbusProtocoll::dhcp_lastFunc && func != TvbusProtocoll::func_error){
				FdroppedNoAddr++;
				return;
			}
			FserialStream.send(_buf,_size);
		}

		/**
		 * the USB module passes all messages of the bus: only ours and broadcasts.
		 * Own messages that come back (echo) are dropped by the source address; without
		 * an address only the own dhcp request can be recognised (alias). Header-only
		 * broadcasts without an address (imServer, query) look the same from every node
		 * and cannot be told apart: an echo of the own imServer makes the PC stay a
		 * passive dhcp member, which is fine next to the modules.
		 */
		bool readMessage(typename Tstream::TmessageBufferRX* _msg) override{
			typedef Tvbus485ProtStream Tps;
			const auto bc = Tps::ADDR_BROADCAST().raw();
			auto dst = _msg->data[Tps::OFS_DEST];
			auto src = _msg->data[Tps::OFS_SRC];
			auto my = Fnet.myAddr().raw();
			if (dst != my && dst != bc)
				return true;
			if (my != bc && src == my){
				Fechoes++;
				return true;
			}
			if (src == bc && _msg->data[Tps::OFS_FUNC] == TvbusProtocoll::dhcp_req){
				Tps ps;
				ps.init(_msg->data,_msg->length);
				typename Tps::t_prot_cs cs;
				if (ps.readVal(cs) && Fnet.isMyAlias(ps)){
					Fechoes++;
					return true;
				}
			}
			return Tbase::readMessage(_msg);
		}

		void exec_applyToNet(Tevent* _ev) override { (void)_ev; }

		void execute(Tevent* _ev) override {
			//connected (also again after a loss): nothing went out before (the stream
			//drops it), the dhcp request of the start included
			if (_ev == &FevOpened){
				Fnet.restart();
				return;
			}
			Tbase::execute(_ev);
		}
};

typedef TvbusSpikeSerialT<vbusSpike::TserialPort> TvbusSpikeSerial;
typedef TvbusSpikeSerialT<vbusSpike::Td2xxPort> TvbusSpikeD2xx;

#endif
