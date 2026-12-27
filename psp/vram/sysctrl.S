/* La única función de SystemCtrl (custom firmware) que usa este módulo, para no depender de libpspsystemctrl_kernel: el compilador de Windows no la trae. */
	.set noreorder
#include "pspimport.s"
	IMPORT_START "SystemCtrlForKernel",0x00090000
	IMPORT_FUNC "SystemCtrlForKernel",0x159AF5CC,sctrlHENFindFunction
