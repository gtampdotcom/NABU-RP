// cpu_ops.inc -- the 65C02's opcodes: the switch from Handy's c65c02.h
// (libretro-handy bc55d46). Altered for Parrot Cart: the switch is a table
// of the cases' addresses (GCC's labels as values): each case is op_XX,
// and goto op_end where it had break, so an opcode costs one jump through
// the table and no range test. RTI ends a run of instructions
// (CPU_RUN_END) where it may put the CPU back to sleep. VENDORED.md has
// the rest.
//
//
// Copyright (c) 2004 K. Wilkins
//
// This software is provided 'as-is', without any express or implied warranty.
// In no event will the authors be held liable for any damages arising from
// the use of this software.
//
// Permission is granted to anyone to use this software for any purpose,
// including commercial applications, and to alter it and redistribute it
// freely, subject to the following restrictions:
//
// 1. The origin of this software must not be misrepresented; you must not
//    claim that you wrote the original software. If you use this software
//    in a product, an acknowledgment in the product documentation would be
//    appreciated but is not required.
//
// 2. Altered source versions must be plainly marked as such, and must not
//    be misrepresented as being the original software.
//
// 3. This notice may not be removed or altered from any source distribution.
//

         {
         static const void *const cpu_op[256] = {
            &&op_00, &&op_01, &&op_02, &&op_03, &&op_04, &&op_05, &&op_06, &&op_07,
            &&op_08, &&op_09, &&op_0A, &&op_0B, &&op_0C, &&op_0D, &&op_0E, &&op_0F,
            &&op_10, &&op_11, &&op_12, &&op_13, &&op_14, &&op_15, &&op_16, &&op_17,
            &&op_18, &&op_19, &&op_1A, &&op_1B, &&op_1C, &&op_1D, &&op_1E, &&op_1F,
            &&op_20, &&op_21, &&op_22, &&op_23, &&op_24, &&op_25, &&op_26, &&op_27,
            &&op_28, &&op_29, &&op_2A, &&op_2B, &&op_2C, &&op_2D, &&op_2E, &&op_2F,
            &&op_30, &&op_31, &&op_32, &&op_33, &&op_34, &&op_35, &&op_36, &&op_37,
            &&op_38, &&op_39, &&op_3A, &&op_3B, &&op_3C, &&op_3D, &&op_3E, &&op_3F,
            &&op_40, &&op_41, &&op_42, &&op_43, &&op_44, &&op_45, &&op_46, &&op_47,
            &&op_48, &&op_49, &&op_4A, &&op_4B, &&op_4C, &&op_4D, &&op_4E, &&op_4F,
            &&op_50, &&op_51, &&op_52, &&op_53, &&op_54, &&op_55, &&op_56, &&op_57,
            &&op_58, &&op_59, &&op_5A, &&op_5B, &&op_5C, &&op_5D, &&op_5E, &&op_5F,
            &&op_60, &&op_61, &&op_62, &&op_63, &&op_64, &&op_65, &&op_66, &&op_67,
            &&op_68, &&op_69, &&op_6A, &&op_6B, &&op_6C, &&op_6D, &&op_6E, &&op_6F,
            &&op_70, &&op_71, &&op_72, &&op_73, &&op_74, &&op_75, &&op_76, &&op_77,
            &&op_78, &&op_79, &&op_7A, &&op_7B, &&op_7C, &&op_7D, &&op_7E, &&op_7F,
            &&op_80, &&op_81, &&op_82, &&op_83, &&op_84, &&op_85, &&op_86, &&op_87,
            &&op_88, &&op_89, &&op_8A, &&op_8B, &&op_8C, &&op_8D, &&op_8E, &&op_8F,
            &&op_90, &&op_91, &&op_92, &&op_93, &&op_94, &&op_95, &&op_96, &&op_97,
            &&op_98, &&op_99, &&op_9A, &&op_9B, &&op_9C, &&op_9D, &&op_9E, &&op_9F,
            &&op_A0, &&op_A1, &&op_A2, &&op_A3, &&op_A4, &&op_A5, &&op_A6, &&op_A7,
            &&op_A8, &&op_A9, &&op_AA, &&op_AB, &&op_AC, &&op_AD, &&op_AE, &&op_AF,
            &&op_B0, &&op_B1, &&op_B2, &&op_B3, &&op_B4, &&op_B5, &&op_B6, &&op_B7,
            &&op_B8, &&op_B9, &&op_BA, &&op_BB, &&op_BC, &&op_BD, &&op_BE, &&op_BF,
            &&op_C0, &&op_C1, &&op_C2, &&op_C3, &&op_C4, &&op_C5, &&op_C6, &&op_C7,
            &&op_C8, &&op_C9, &&op_CA, &&op_CB, &&op_CC, &&op_CD, &&op_CE, &&op_CF,
            &&op_D0, &&op_D1, &&op_D2, &&op_D3, &&op_D4, &&op_D5, &&op_D6, &&op_D7,
            &&op_D8, &&op_D9, &&op_DA, &&op_DB, &&op_DC, &&op_DD, &&op_DE, &&op_DF,
            &&op_E0, &&op_E1, &&op_E2, &&op_E3, &&op_E4, &&op_E5, &&op_E6, &&op_E7,
            &&op_E8, &&op_E9, &&op_EA, &&op_EB, &&op_EC, &&op_ED, &&op_EE, &&op_EF,
            &&op_F0, &&op_F1, &&op_F2, &&op_F3, &&op_F4, &&op_F5, &&op_F6, &&op_F7,
            &&op_F8, &&op_F9, &&op_FA, &&op_FB, &&op_FC, &&op_FD, &&op_FE, &&op_FF,
         };
         goto *cpu_op[(UBYTE)mOpcode];


            //
            // 0x00
            //
            op_00:
               gSystemCycleCount+=(1+(6*CPU_RDWR_CYC));
               // IMPLIED
               xBRK();
               goto op_end;
            op_01:
               gSystemCycleCount+=(1+(5*CPU_RDWR_CYC));
               xINDIRECT_X();
               xORA();
               goto op_end;
            op_02:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;
            op_03:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;
            op_04:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               xZEROPAGE();
               xTSB();
               goto op_end;
            op_05:
               gSystemCycleCount+=(1+(2*CPU_RDWR_CYC));
               xZEROPAGE();
               xORA();
               goto op_end;
            op_06:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               xZEROPAGE();
               xASL();
               goto op_end;
            op_07:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;

            op_08:
               gSystemCycleCount+=(1+(2*CPU_RDWR_CYC));
               // IMPLIED
               xPHP();
               goto op_end;
            op_09:
               gSystemCycleCount+=(1+(2*CPU_RDWR_CYC));
               xIMMEDIATE();
               xORA();
               goto op_end;
            op_0A:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // IMPLIED
               xASLA();
               goto op_end;
            op_0B:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;
            op_0C:
               gSystemCycleCount+=(1+(5*CPU_RDWR_CYC));
               xABSOLUTE();
               xTSB();
               goto op_end;
            op_0D:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               xABSOLUTE();
               xORA();
               goto op_end;
            op_0E:
               gSystemCycleCount+=(1+(5*CPU_RDWR_CYC));
               xABSOLUTE();
               xASL();
               goto op_end;
            op_0F:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;

               //
               // 0x10
               //
            op_10:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // RELATIVE (IN FUNCTION)
               xBPL();
               goto op_end;
            op_11:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               xINDIRECT_Y();
               xORA();
               goto op_end;
            op_12:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               xINDIRECT();
               xORA();
               goto op_end;
            op_13:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;
            op_14:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               xZEROPAGE();
               xTRB();
               goto op_end;
            op_15:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               xZEROPAGE_X();
               xORA();
               goto op_end;
            op_16:
               gSystemCycleCount+=(1+(5*CPU_RDWR_CYC));
               xZEROPAGE_X();
               xASL();
               goto op_end;
            op_17:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;

            op_18:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // IMPLIED
               xCLC();
               goto op_end;
            op_19:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               xABSOLUTE_Y();
               xORA();
               goto op_end;
            op_1A:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // IMPLIED
               xINCA();
               goto op_end;
            op_1B:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;
            op_1C:
               gSystemCycleCount+=(1+(5*CPU_RDWR_CYC));
               xABSOLUTE();
               xTRB();
               goto op_end;
            op_1D:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               xABSOLUTE_X();
               xORA();
               goto op_end;
            op_1E:
               gSystemCycleCount+=(1+(6*CPU_RDWR_CYC));
               xABSOLUTE_X();
               xASL();
               goto op_end;
            op_1F:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;

               //
               // 0x20
               //
            op_20:
               gSystemCycleCount+=(1+(5*CPU_RDWR_CYC));
               xABSOLUTE();
               xJSR();
               goto op_end;
            op_21:
               gSystemCycleCount+=(1+(5*CPU_RDWR_CYC));
               xINDIRECT_X();
               xAND();
               goto op_end;
            op_22:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;
            op_23:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;
            op_24:
               gSystemCycleCount+=(1+(2*CPU_RDWR_CYC));
               xZEROPAGE();
               xBIT();
               goto op_end;
            op_25:
               gSystemCycleCount+=(1+(2*CPU_RDWR_CYC));
               xZEROPAGE();
               xAND();
               goto op_end;
            op_26:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               xZEROPAGE();
               xROL();
               goto op_end;
            op_27:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;

            op_28:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               // IMPLIED
               xPLP();
               goto op_end;
            op_29:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               xIMMEDIATE();
               xAND();
               goto op_end;
            op_2A:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // IMPLIED
               xROLA();
               goto op_end;
            op_2B:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;
            op_2C:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               xABSOLUTE();
               xBIT();
               goto op_end;
            op_2D:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               xABSOLUTE();
               xAND();
               goto op_end;
            op_2E:
               gSystemCycleCount+=(1+(5*CPU_RDWR_CYC));
               xABSOLUTE();
               xROL();
               goto op_end;
            op_2F:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;

               //
               // 0x30
               //
            op_30:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // RELATIVE (IN FUNCTION)
               xBMI();
               goto op_end;
            op_31:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               xINDIRECT_Y();
               xAND();
               goto op_end;
            op_32:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               xINDIRECT();
               xAND();
               goto op_end;
            op_33:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;
            op_34:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               xZEROPAGE_X();
               xBIT();
               goto op_end;
            op_35:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               xZEROPAGE_X();
               xAND();
               goto op_end;
            op_36:
               gSystemCycleCount+=(1+(5*CPU_RDWR_CYC));
               xZEROPAGE_X();
               xROL();
               goto op_end;
            op_37:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;

            op_38:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // IMPLIED
               xSEC();
               goto op_end;
            op_39:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               xABSOLUTE_Y();
               xAND();
               goto op_end;
            op_3A:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // IMPLIED
               xDECA();
               goto op_end;
            op_3B:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;
            op_3C:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               xABSOLUTE_X();
               xBIT();
               goto op_end;
            op_3D:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               xABSOLUTE_X();
               xAND();
               goto op_end;
            op_3E:
               gSystemCycleCount+=(1+(6*CPU_RDWR_CYC));
               xABSOLUTE_X();
               xROL();
               goto op_end;
            op_3F:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;

               //
               // 0x40
               //
            op_40:
               gSystemCycleCount+=(1+(5*CPU_RDWR_CYC));
               // Only clear IRQ if this is not a BRK instruction based RTI

               // B flag is on the stack cant test the flag
               int tmp;
               PULL(tmp);
               PUSH (tmp);
               if(!(tmp&0x10))
               {
                  gSystemCPUSleep=gSystemCPUSleep_Saved;
                  CPU_RUN_END();   // (Parrot Cart: asleep again, maybe: the run ends)

                  // If were in sleep mode then we need to push the
                  // wakeup counter along by the same number of cycles
                  // we have used during the sleep period
                  if(gSystemCPUSleep)
                  {
                     gCPUWakeupTime+=gSystemCycleCount-gIRQEntryCycle;
                  }
               }
               // IMPLIED
               xRTI();
               goto op_end;
            op_41:
               gSystemCycleCount+=(1+(5*CPU_RDWR_CYC));
               xINDIRECT_X();
               xEOR();
               goto op_end;
            op_42:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;
            op_43:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;
            op_44:
               gSystemCycleCount+=(1+(2*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;
            op_45:
               gSystemCycleCount+=(1+(2*CPU_RDWR_CYC));
               xZEROPAGE();
               xEOR();
               goto op_end;
            op_46:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               xZEROPAGE();
               xLSR();
               goto op_end;
            op_47:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;

            op_48:
               gSystemCycleCount+=(1+(2*CPU_RDWR_CYC));
               // IMPLIED
               xPHA();
               goto op_end;
            op_49:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               xIMMEDIATE();
               xEOR();
               goto op_end;
            op_4A:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // IMPLIED
               xLSRA();
               goto op_end;
            op_4B:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;
            op_4C:
               gSystemCycleCount+=(1+(2*CPU_RDWR_CYC));
               xABSOLUTE();
               xJMP();
               goto op_end;
            op_4D:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               xABSOLUTE();
               xEOR();
               goto op_end;
            op_4E:
               gSystemCycleCount+=(1+(5*CPU_RDWR_CYC));
               xABSOLUTE();
               xLSR();
               goto op_end;
            op_4F:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;

               //
               // 0x50
               //
            op_50:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // RELATIVE (IN FUNCTION)
               xBVC();
               goto op_end;
            op_51:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               xINDIRECT_Y();
               xEOR();
               goto op_end;
            op_52:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               xINDIRECT();
               xEOR();
               goto op_end;
            op_53:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;
            op_54:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;
            op_55:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               xZEROPAGE_X();
               xEOR();
               goto op_end;
            op_56:
               gSystemCycleCount+=(1+(5*CPU_RDWR_CYC));
               xZEROPAGE_X();
               xLSR();
               goto op_end;
            op_57:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;

            op_58:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // IMPLIED
               xCLI();
               goto op_end;
            op_59:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               xABSOLUTE_Y();
               xEOR();
               goto op_end;
            op_5A:
               gSystemCycleCount+=(1+(2*CPU_RDWR_CYC));
               // IMPLIED
               xPHY();
               goto op_end;
            op_5B:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;
            op_5C:
               gSystemCycleCount+=(1+(7*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;
            op_5D:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               xABSOLUTE_X();
               xEOR();
               goto op_end;
            op_5E:
               gSystemCycleCount+=(1+(6*CPU_RDWR_CYC));
               xABSOLUTE_X();
               xLSR();
               goto op_end;
            op_5F:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;

               //
               // 0x60
               //
            op_60:
               gSystemCycleCount+=(1+(5*CPU_RDWR_CYC));
               // IMPLIED
               xRTS();
               goto op_end;
            op_61:
               gSystemCycleCount+=(1+(5*CPU_RDWR_CYC));
               xINDIRECT_X();
               xADC();
               goto op_end;
            op_62:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;
            op_63:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;
            op_64:
               gSystemCycleCount+=(1+(2*CPU_RDWR_CYC));
               xZEROPAGE();
               xSTZ();
               goto op_end;
            op_65:
               gSystemCycleCount+=(1+(2*CPU_RDWR_CYC));
               xZEROPAGE();
               xADC();
               goto op_end;
            op_66:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               xZEROPAGE();
               xROR();
               goto op_end;
            op_67:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;

            op_68:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               // IMPLIED
               xPLA();
               goto op_end;
            op_69:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               xIMMEDIATE();
               xADC();
               goto op_end;
            op_6A:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // IMPLIED
               xRORA();
               goto op_end;
            op_6B:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;
            op_6C:
               gSystemCycleCount+=(1+(5*CPU_RDWR_CYC));
               xINDIRECT_ABSOLUTE();
               xJMP();
               goto op_end;
            op_6D:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               xABSOLUTE();
               xADC();
               goto op_end;
            op_6E:
               gSystemCycleCount+=(1+(5*CPU_RDWR_CYC));
               xABSOLUTE();
               xROR();
               goto op_end;
            op_6F:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;

               //
               // 0x70
               //
            op_70:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // RELATIVE (IN FUNCTION)
               xBVS();
               goto op_end;
            op_71:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               xINDIRECT_Y();
               xADC();
               goto op_end;
            op_72:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               xINDIRECT();
               xADC();
               goto op_end;
            op_73:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;
            op_74:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               xZEROPAGE_X();
               xSTZ();
               goto op_end;
            op_75:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               xZEROPAGE_X();
               xADC();
               goto op_end;
            op_76:
               gSystemCycleCount+=(1+(5*CPU_RDWR_CYC));
               xZEROPAGE_X();
               xROR();
               goto op_end;
            op_77:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;

            op_78:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // IMPLIED
               xSEI();
               goto op_end;
            op_79:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               xABSOLUTE_Y();
               xADC();
               goto op_end;
            op_7A:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               // IMPLIED
               xPLY();
               goto op_end;
            op_7B:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;
            op_7C:
               gSystemCycleCount+=(1+(5*CPU_RDWR_CYC));
               xINDIRECT_ABSOLUTE_X();
               xJMP();
               goto op_end;
            op_7D:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               xABSOLUTE_X();
               xADC();
               goto op_end;
            op_7E:
               gSystemCycleCount+=(1+(6*CPU_RDWR_CYC));
               xABSOLUTE_X();
               xROR();
               goto op_end;
            op_7F:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;

               //
               // 0x80
               //
            op_80:
               gSystemCycleCount+=(1+(2*CPU_RDWR_CYC));
               // RELATIVE (IN FUNCTION)
               xBRA();
               goto op_end;
            op_81:
               gSystemCycleCount+=(1+(5*CPU_RDWR_CYC));
               xINDIRECT_X();
               xSTA();
               goto op_end;
            op_82:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;
            op_83:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;
            op_84:
               gSystemCycleCount+=(1+(2*CPU_RDWR_CYC));
               xZEROPAGE();
               xSTY();
               goto op_end;
            op_85:
               gSystemCycleCount+=(1+(2*CPU_RDWR_CYC));
               xZEROPAGE();
               xSTA();
               goto op_end;
            op_86:
               gSystemCycleCount+=(1+(2*CPU_RDWR_CYC));
               xZEROPAGE();
               xSTX();
               goto op_end;
            op_87:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;

            op_88:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // IMPLIED
               xDEY();
               goto op_end;
            op_89:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               xIMMEDIATE();
               xBIT();
               goto op_end;
            op_8A:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // IMPLIED
               xTXA();
               goto op_end;
            op_8B:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;
            op_8C:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               xABSOLUTE();
               xSTY();
               goto op_end;
            op_8D:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               xABSOLUTE();
               xSTA();
               goto op_end;
            op_8E:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               xABSOLUTE();
               xSTX();
               goto op_end;
            op_8F:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;

               //
               // 0x90
               //
            op_90:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // RELATIVE (IN FUNCTION)
               xBCC();
               goto op_end;
            op_91:
               gSystemCycleCount+=(1+(5*CPU_RDWR_CYC));
               xINDIRECT_Y();
               xSTA();
               goto op_end;
            op_92:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               xINDIRECT();
               xSTA();
               goto op_end;
            op_93:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;
            op_94:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               xZEROPAGE_X();
               xSTY();
               goto op_end;
            op_95:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               xZEROPAGE_X();
               xSTA();
               goto op_end;
            op_96:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               xZEROPAGE_Y();
               xSTX();
               goto op_end;
            op_97:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;

            op_98:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // IMPLIED
               xTYA();
               goto op_end;
            op_99:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               xABSOLUTE_Y();
               xSTA();
               goto op_end;
            op_9A:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // IMPLIED
               xTXS();
               goto op_end;
            op_9B:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;
            op_9C:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               xABSOLUTE();
               xSTZ();
               goto op_end;
            op_9D:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               xABSOLUTE_X();
               xSTA();
               goto op_end;
            op_9E:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               xABSOLUTE_X();
               xSTZ();
               goto op_end;
            op_9F:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;

               //
               // 0xA0
               //
            op_A0:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               xIMMEDIATE();
               xLDY();
               goto op_end;
            op_A1:
               gSystemCycleCount+=(1+(5*CPU_RDWR_CYC));
               xINDIRECT_X();
               xLDA();
               goto op_end;
            op_A2:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               xIMMEDIATE();
               xLDX();
               goto op_end;
            op_A3:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;
            op_A4:
               gSystemCycleCount+=(1+(2*CPU_RDWR_CYC));
               xZEROPAGE();
               xLDY();
               goto op_end;
            op_A5:
               gSystemCycleCount+=(1+(2*CPU_RDWR_CYC));
               xZEROPAGE();
               xLDA();
               goto op_end;
            op_A6:
               gSystemCycleCount+=(1+(2*CPU_RDWR_CYC));
               xZEROPAGE();
               xLDX();
               goto op_end;
            op_A7:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;

            op_A8:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // IMPLIED
               xTAY();
               goto op_end;
            op_A9:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               xIMMEDIATE();
               xLDA();
               goto op_end;
            op_AA:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // IMPLIED
               xTAX();
               goto op_end;
            op_AB:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;
            op_AC:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               xABSOLUTE();
               xLDY();
               goto op_end;
            op_AD:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               xABSOLUTE();
               xLDA();
               goto op_end;
            op_AE:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               xABSOLUTE();
               xLDX();
               goto op_end;
            op_AF:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;

               //
               // 0xB0
               //
            op_B0:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // RELATIVE (IN FUNCTION)
               xBCS();
               goto op_end;
            op_B1:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               xINDIRECT_Y();
               xLDA();
               goto op_end;
            op_B2:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               xINDIRECT();
               xLDA();
               goto op_end;
            op_B3:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;
            op_B4:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               xZEROPAGE_X();
               xLDY();
               goto op_end;
            op_B5:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               xZEROPAGE_X();
               xLDA();
               goto op_end;
            op_B6:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               xZEROPAGE_Y();
               xLDX();
               goto op_end;
            op_B7:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;

            op_B8:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // IMPLIED
               xCLV();
               goto op_end;
            op_B9:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               xABSOLUTE_Y();
               xLDA();
               goto op_end;
            op_BA:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // IMPLIED
               xTSX();
               goto op_end;
            op_BB:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;
            op_BC:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               xABSOLUTE_X();
               xLDY();
               goto op_end;
            op_BD:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               xABSOLUTE_X();
               xLDA();
               goto op_end;
            op_BE:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               xABSOLUTE_Y();
               xLDX();
               goto op_end;
            op_BF:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;

               //
               // 0xC0
               //
            op_C0:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               xIMMEDIATE();
               xCPY();
               goto op_end;
            op_C1:
               gSystemCycleCount+=(1+(5*CPU_RDWR_CYC));
               xINDIRECT_X();
               xCMP();
               goto op_end;
            op_C2:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;
            op_C3:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;
            op_C4:
               gSystemCycleCount+=(1+(2*CPU_RDWR_CYC));
               xZEROPAGE();
               xCPY();
               goto op_end;
            op_C5:
               gSystemCycleCount+=(1+(2*CPU_RDWR_CYC));
               xZEROPAGE();
               xCMP();
               goto op_end;
            op_C6:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               xZEROPAGE();
               xDEC();
               goto op_end;
            op_C7:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;

            op_C8:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // IMPLIED
               xINY();
               goto op_end;
            op_C9:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               xIMMEDIATE();
               xCMP();
               goto op_end;
            op_CA:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // IMPLIED
               xDEX();
               goto op_end;
            op_CB:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // IMPLIED
               xWAI();
               goto op_end;
            op_CC:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               xABSOLUTE();
               xCPY();
               goto op_end;
            op_CD:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               xABSOLUTE();
               xCMP();
               goto op_end;
            op_CE:
               gSystemCycleCount+=(1+(5*CPU_RDWR_CYC));
               xABSOLUTE();
               xDEC();
               goto op_end;
            op_CF:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;

               //
               // 0xD0
               //
            op_D0:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // RELATIVE (IN FUNCTION)
               xBNE();
               goto op_end;
            op_D1:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               xINDIRECT_Y();
               xCMP();
               goto op_end;
            op_D2:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               xINDIRECT();
               xCMP();
               goto op_end;
            op_D3:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;
            op_D4:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;
            op_D5:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               xZEROPAGE_X();
               xCMP();
               goto op_end;
            op_D6:
               gSystemCycleCount+=(1+(5*CPU_RDWR_CYC));
               xZEROPAGE_X();
               xDEC();
               goto op_end;
            op_D7:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;

            op_D8:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // IMPLIED
               xCLD();
               goto op_end;
            op_D9:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               xABSOLUTE_Y();
               xCMP();
               goto op_end;
            op_DA:
               gSystemCycleCount+=(1+(2*CPU_RDWR_CYC));
               // IMPLIED
               xPHX();
               goto op_end;
            op_DB:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // IMPLIED
               xSTP();
               goto op_end;
            op_DC:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;
            op_DD:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               xABSOLUTE_X();
               xCMP();
               goto op_end;
            op_DE:
               gSystemCycleCount+=(1+(6*CPU_RDWR_CYC));
               xABSOLUTE_X();
               xDEC();
               goto op_end;
            op_DF:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;

               //
               // 0xE0
               //
            op_E0:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               xIMMEDIATE();
               xCPX();
               goto op_end;
            op_E1:
               gSystemCycleCount+=(1+(5*CPU_RDWR_CYC));
               xINDIRECT_X();
               xSBC();
               goto op_end;
            op_E2:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;
            op_E3:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;
            op_E4:
               gSystemCycleCount+=(1+(2*CPU_RDWR_CYC));
               xZEROPAGE();
               xCPX();
               goto op_end;
            op_E5:
               gSystemCycleCount+=(1+(2*CPU_RDWR_CYC));
               xZEROPAGE();
               xSBC();
               goto op_end;
            op_E6:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               xZEROPAGE();
               xINC();
               goto op_end;
            op_E7:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;

            op_E8:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // IMPLIED
               xINX();
               goto op_end;
            op_E9:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               xIMMEDIATE();
               xSBC();
               goto op_end;
            op_EA:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // IMPLIED
               xNOP();
               goto op_end;
            op_EB:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;
            op_EC:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               xABSOLUTE();
               xCPX();
               goto op_end;
            op_ED:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               xABSOLUTE();
               xSBC();
               goto op_end;
            op_EE:
               gSystemCycleCount+=(1+(5*CPU_RDWR_CYC));
               xABSOLUTE();
               xINC();
               goto op_end;
            op_EF:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;

               //
               // 0xF0
               //
            op_F0:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // RELATIVE (IN FUNCTION)
               xBEQ();
               goto op_end;
            op_F1:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               xINDIRECT_Y();
               xSBC();
               goto op_end;
            op_F2:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               xINDIRECT();
               xSBC();
               goto op_end;
            op_F3:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;
            op_F4:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;
            op_F5:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               xZEROPAGE_X();
               xSBC();
               goto op_end;
            op_F6:
               gSystemCycleCount+=(1+(5*CPU_RDWR_CYC));
               xZEROPAGE_X();
               xINC();
               goto op_end;
            op_F7:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;

            op_F8:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // IMPLIED
               xSED();
               goto op_end;
            op_F9:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               xABSOLUTE_Y();
               xSBC();
               goto op_end;
            op_FA:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               // IMPLIED
               xPLX();
               goto op_end;
            op_FB:
               gSystemCycleCount+=(1+(1*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;
            op_FC:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;
            op_FD:
               gSystemCycleCount+=(1+(3*CPU_RDWR_CYC));
               xABSOLUTE_X();
               xSBC();
               goto op_end;
            op_FE:
               gSystemCycleCount+=(1+(6*CPU_RDWR_CYC));
               xABSOLUTE_X();
               xINC();
               goto op_end;
            op_FF:
               gSystemCycleCount+=(1+(4*CPU_RDWR_CYC));
               // *** ILLEGAL ***
               xILLEGAL();
               goto op_end;
         }
