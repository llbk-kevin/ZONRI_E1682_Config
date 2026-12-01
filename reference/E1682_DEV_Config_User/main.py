#!/usr/bin/env python
# -*- coding:utf-8 -*-
import sys
import socket
#import queue
import time
import threading
import numpy as np
from PyQt5 import QtCore, QtGui, QtWidgets
from Mgui import Ui_MainWindow
from PyQt5.QtCore import QTimer
import ctypes
import inspect

SEND_BUF_SIZE = 4096
RECV_BUF_SIZE = 10000

class MyGraphWindow(QtWidgets.QMainWindow, Ui_MainWindow):
    def __init__(self):
        super(MyGraphWindow, self).__init__()
        self.setupUi(self)  # 初始化窗口
        self.ZRLOGO.setPixmap(QtGui.QPixmap("ZR_LOGO.png"))
        self.TcpConBtn.clicked.connect(self.Tcp_Connect)
        self.TcpDisconBtn.clicked.connect(self.Tcp_Close)
        self.Set_All_Btn.clicked.connect(self.Set_all_netpar_fun)
        self.Dev_Reset_Btn.clicked.connect(self.Send_Reset_com)
        self.Restore_MAC_Btn.clicked.connect(self.Restore_MAC_fun)
        self.Get_DeviceMsg_Btn.clicked.connect(self.Get_DeviceMsg)

        self.ACQ_Freq.textChanged.connect(self.UpdateDisFreq)
        self.Set_ACQF_Btn.clicked.connect(self.Send_SetFreq_com)
        self.Set_5VInDefu_Btn.clicked.connect(self.Set_5VInDefu_com)
        self.Set_10VInDefu_Btn.clicked.connect(self.Set_10VInDefu_com)
        self.Set_Dout_Defu.clicked.connect(self.Set_Dout_Defu_com)

        self.SET_CNT1_Btn.clicked.connect(self.SET_CNT1_com)
        self.SET_CNT2_Btn.clicked.connect(self.SET_CNT2_com)
        self.GET_CNT_Btn.clicked.connect(self.GET_CNT_com)
        self.GET_DIN_Btn.clicked.connect(self.GET_DIN_com)

        
        self.TcpConBtn.setEnabled(True)
        self.TcpDisconBtn.setEnabled(False)
        self.Set_All_Btn.setEnabled(False)
        self.Dev_Reset_Btn.setEnabled(False)
        self.Restore_MAC_Btn.setEnabled(False)
        self.Get_DeviceMsg_Btn.setEnabled(False)
        self.Get_DeviceMsg_Btn.setEnabled(False)

        self.tcp_socket = None
        self.T1 = None
        self.T2 = None

        self.UpdateDisFreq()

    def GET_DIN_com(self):
        self.tcp_socket.send(b'\xAA\x55\x07\xCA\xA4\x55\xAA')
        Temp = self.tcp_socket.recv(8)
        self.DIN_Disp.setText(str(Temp[5]))

        
    def SET_CNT1_com(self):
        CNT_Value = self.Counter_Value.text()#获取控件输入数据
        CNT_V = (int(CNT_Value)).to_bytes(length=4,byteorder="little")#获取输入采样率控制字
        self.tcp_socket.send(b'\xAA\x55\x0C\xEA\xA4\x01'+ CNT_V + b'\x55\xAA')
        
    def SET_CNT2_com(self):
        CNT_Value = self.Counter_Value.text()#获取控件输入数据
        CNT_V = (int(CNT_Value)).to_bytes(length=4,byteorder="little")#获取输入采样率控制字
        self.tcp_socket.send(b'\xAA\x55\x0C\xEA\xA4\x02'+ CNT_V + b'\x55\xAA')
        
    def GET_CNT_com(self):
        self.tcp_socket.send(b'\xAA\x55\x07\xEb\xA4\x55\xAA')
        Temp = self.tcp_socket.recv(15)
        self.CNT1_Disp.setText(str(Temp[8]*16777216 + Temp[7]*65536 + Temp[6]*256 + Temp[5]))
        self.CNT2_Disp.setText(str(Temp[12]*16777216 + Temp[11]*65536 + Temp[10]*256 + Temp[9]))

    def Set_Dout_Defu_com(self):
        DoutTemp = 0
        if self.Dout0_Status.isChecked():
            DoutTemp = DoutTemp+1
        if self.Dout1_Status.isChecked():
            DoutTemp = DoutTemp+2
        if self.Dout2_Status.isChecked():
            DoutTemp = DoutTemp+4
        if self.Dout3_Status.isChecked():
            DoutTemp = DoutTemp+8
        DoutB = DoutTemp.to_bytes(length=1,byteorder="little")
        print(DoutTemp)
        self.tcp_socket.send(b'\xAA\x55\x08\xDA\xA4'+DoutB+b'\x55\xAA')
        
    def Set_5VInDefu_com(self):
        self.tcp_socket.send(b'\xAA\x55\x09\xE2\xA3\x01\x02\x55\xAA')
    def Set_10VInDefu_com(self):#设置默认输入范围
        self.tcp_socket.send(b'\xAA\x55\x09\xE2\xA3\x02\x02\x55\xAA')

        
    def Send_SetFreq_com(self):#设置默认采样率
        Freq_value = self.ACQ_Freq.text()#获取控件输入数据
        Fvalue = (int(Freq_value)).to_bytes(length=2,byteorder="little")#获取输入采样率控制字
        self.tcp_socket.send(b'\xAA\x55\x0A\xD0\xA3'+ Fvalue + b'\x02\x55\xAA')

    def UpdateDisFreq(self):
        Freq_value = self.ACQ_Freq.text()#获取控件输入数据
        FValue = 130000/(int(Freq_value))
        if FValue<=200:
            self.DisACQFreq.setText(str(FValue)[0:7]+"Ksps")
        else:
            self.DisACQFreq.setText("Out Range")
            

    def Get_netall_fun(self):
        strs = "User-set network parameters:\n"
        strs = strs + "Fixed MAC address:\n"
        self.Net_all_Disp.setPlainText(strs)
        #self.Net_all_Disp.setPlainText("Fixed MAC address:\n")

    def Get_DeviceMsg(self):
        self.tcp_socket.send(b'\xAA\x55\x0B\x52\xA4\x13\xA4\xF1\xC5\x55\xAA')#以16进制发送
        DMag = self.tcp_socket.recv(46)
        strs = " Device Message :"+"\n"
        #strs = strs + " -----------------------------------"+"\n"
        strs = strs + " Device ID: "+(str(hex(DMag[5])[2:])).zfill(2)+(str(hex(DMag[6])[2:])).zfill(2)+(str(hex(DMag[7])[2:])).zfill(2)+(str(hex(DMag[8])[2:])).zfill(2)+"\n"
        #strs = strs + " -----------------------------------"+"\n"
        strs = strs + " Hardware Version: " +(str(hex(DMag[9])[2:])).zfill(2)+(str(hex(DMag[10])[2:])).zfill(2)+(str(hex(DMag[11])[2:])).zfill(2)+(str(hex(DMag[12])[2:])).zfill(2)+ "\n"
        #strs = strs + " -----------------------------------"+"\n"
        strs = strs + " Software Version: " +(str(hex(DMag[13])[2:])).zfill(2)+(str(hex(DMag[14])[2:])).zfill(2)+(str(hex(DMag[15])[2:])).zfill(2)+(str(hex(DMag[16])[2:])).zfill(2)+ "\n"
        #strs = strs + " -----------------------------------"+"\n"
        strs = strs + " IP address: "+str(int(DMag[17]))+"."+str(int(DMag[18]))+"."+ str(int(DMag[19]))+"."+ str(int(DMag[20]))+"\n"
        #strs = strs + " -----------------------------------"+"\n"
        strs = strs + " Port: "+str(int(DMag[21]) + int(DMag[22])*256 ) + "\n"
        #strs = strs + " -----------------------------------"+"\n"
        strs = strs + " Net Mark: " +str(int(DMag[23]))+"."+str(int(DMag[24]))+"."+ str(int(DMag[25]))+"."+ str(int(DMag[26]))+"\n"
        #strs = strs + " -----------------------------------"+"\n"
        strs = strs + " Gateway Address: " +str(int(DMag[27]))+"."+str(int(DMag[28]))+"."+ str(int(DMag[29]))+"."+ str(int(DMag[30]))+"\n"
        #strs = strs + " -----------------------------------"+"\n"
        strs = strs + " MAC Address: " +(str(hex(DMag[31])[2:])).zfill(2)+(str(hex(DMag[32])[2:])).zfill(2)+(str(hex(DMag[33])[2:])).zfill(2)+(str(hex(DMag[34])[2:])).zfill(2)+\
               (str(hex(DMag[35])[2:])).zfill(2)+(str(hex(DMag[36])[2:])).zfill(2)+"\n"+"\n"
        #strs = strs + " -----------------------------------"+"\n"
        strs = strs + " PowerUp Input Range: "
        if(DMag[37] == 1):strs = strs + "±5V"+"\n"
        if(DMag[37] == 2):strs = strs + "±10V"+"\n"
        strs = strs + " PowerUp Sample Range: "+str(130000/(int(DMag[41]*256+DMag[40])))[0:7]+"Ksps"+"\n"
        strs = strs + " Number of runs: "+ str(int(DMag[39])*256+int(DMag[38]))
        self.Net_all_Disp.setPlainText(strs)
        
    def Set_Device_Messages(self):
        D_ID = self.Device_id.text().split('-')
        HW_V = self.hw_version.text().split('-')
        SW_V = self.sw_version.text().split('-')
        ID0 = bytes([(int(D_ID[0],16))])
        ID1 = bytes([(int(D_ID[1],16))])
        ID2 = bytes([(int(D_ID[2],16))])
        ID3 = bytes([(int(D_ID[3],16))])
        HW0 = bytes([(int(HW_V[0],16))])
        HW1 = bytes([(int(HW_V[1],16))])
        HW2 = bytes([(int(HW_V[2],16))])
        HW3 = bytes([(int(HW_V[3],16))])
        SW0 = bytes([(int(SW_V[0],16))])
        SW1 = bytes([(int(SW_V[1],16))])
        SW2 = bytes([(int(SW_V[2],16))])
        SW3 = bytes([(int(SW_V[3],16))])
        self.tcp_socket.send(b'\xAA\x55\x13\x51\xA4'+ID0+ID1+ID2+ID3+HW0+HW1+HW2+HW3+SW0+SW1+SW2+SW3+b'\x55\xAA')#以16进制发送

    def Tcp_Connect(self):
        _ipaddr = self.IP_INPUT.text()
        _port = self.PORT_INPUT.text()
        try:
            self.tcp_socket = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
            self.tcp_socket.setsockopt(socket.SOL_SOCKET,socket.SO_RCVBUF,RECV_BUF_SIZE)
            self.tcp_socket.settimeout(500)#设置超时
            self.tcp_socket.connect((_ipaddr,int(_port)))
        except Exception as ret:
            pass
        self.TcpConBtn.setEnabled(False)
        self.TcpDisconBtn.setEnabled(True)
        self.Set_All_Btn.setEnabled(True)
        self.Dev_Reset_Btn.setEnabled(True)
        self.Restore_MAC_Btn.setEnabled(True)
        self.Get_DeviceMsg_Btn.setEnabled(True)
        self.Get_DeviceMsg_Btn.setEnabled(True)

        
    def Tcp_Close(self):
        try:
            stop_thread(self.T1)
            stop_thread(self.T2)
        except Exception as ret:
            pass
        try:
            self.tcp_socket.close()
        except Exception as ret:
            print(ret)
            pass
        self.TcpConBtn.setEnabled(True)
        self.TcpDisconBtn.setEnabled(False)
        self.Set_All_Btn.setEnabled(False)
        self.Dev_Reset_Btn.setEnabled(False)
        self.Restore_MAC_Btn.setEnabled(False)
        self.Get_DeviceMsg_Btn.setEnabled(False)



        
    def Send_Reset_com(self):
        self.tcp_socket.send(b'\xAA\x55\x0B\xC0\xA4\x12\xa5\xf0\xce\x55\xAA')
        self.Tcp_Close()

    def Restore_MAC_fun(self):
        self.tcp_socket.send(b'\xAA\x55\x0B\xA1\xA3\x12\x34\x01\x1f\x55\xAA')

    def Set_fixed_mac_fun(self):
        Fixedmac = self.Fixed_mac_input.text().split(':')
        fmc0 = bytes([int(Fixedmac[0],16)])
        fmc1 = bytes([int(Fixedmac[1],16)])
        fmc2 = bytes([int(Fixedmac[2],16)])
        fmc3 = bytes([int(Fixedmac[3],16)])
        fmc4 = bytes([int(Fixedmac[4],16)])
        fmc5 = bytes([int(Fixedmac[5],16)])
        self.tcp_socket.send(b'\xAA\x55\x0D\xA2\xA3'+fmc0+fmc1+fmc2+fmc3+fmc4+fmc5+b'\x55\xAA')

        
    def Set_all_netpar_fun(self):
        Addr = self.Set_addr_input.text().split('.')
        port = self.Set_port_input.text()
        mark = self.Set_mark_input.text().split('.')
        gateways = self.Set_gateway_input.text().split('.')
        Mac_s = self.Set_mac_input.text().split(':')
        port_d0 = (int(port)).to_bytes(length=2,byteorder="little")
        mc0 = bytes([int(Mac_s[0],16)])
        mc1 = bytes([int(Mac_s[1],16)])
        mc2 = bytes([int(Mac_s[2],16)])
        mc3 = bytes([int(Mac_s[3],16)])
        mc4 = bytes([int(Mac_s[4],16)])
        mc5 = bytes([int(Mac_s[5],16)])
        dr0 = bytes([(int(Addr[0]))])
        dr1 = bytes([(int(Addr[1]))])
        dr2 = bytes([(int(Addr[2]))])
        dr3 = bytes([(int(Addr[3]))])
        mk0 = bytes([(int(mark[0]))])
        mk1 = bytes([(int(mark[1]))])
        mk2 = bytes([(int(mark[2]))])
        mk3 = bytes([(int(mark[3]))])
        gw0 = bytes([(int(gateways[0]))])
        gw1 = bytes([(int(gateways[1]))])
        gw2 = bytes([(int(gateways[2]))])
        gw3 = bytes([(int(gateways[3]))])
        self.tcp_socket.send(b'\xAA\x55\x1B\xA0\xA3'+dr0+dr1+dr2+dr3+port_d0+gw0+gw1+gw2+gw3+mk0+mk1+mk2+mk3+mc0+mc1+mc2+mc3+mc4+mc5+b'\x55\xAA')#以16进制发送

    def closeEvent(self,event):
        MyGraphWindow.Tcp_Close(self)

        
def _async_raise(tid, exc_type):
    tid = ctypes.c_long(tid)
    if not inspect.isclass(exc_type):
        exc_type = type(exc_type)
    res = ctypes.pythonapi.PyThreadState_SetAsyncExc(tid, ctypes.py_object(exc_type))
    if res == 0:
        raise ValueError("invalid thread id")
    elif res != 1:
        ctypes.pythonapi.PyThreadState_SetAsyncExc(tid, None)
        raise SystemError("PyThreadState_SetAsyncExc failed")

def stop_thread(thread):#强制关闭线程
    _async_raise(thread.ident, SystemExit)

if __name__ == '__main__':
    app = QtWidgets.QApplication(sys.argv)
    ZrWin = MyGraphWindow()
    ZrWin.show()
    sys.exit(app.exec_())


