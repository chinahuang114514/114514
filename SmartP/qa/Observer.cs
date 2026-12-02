using System;
using System.IO;
class Observer {
 static int Main(string[] args) {
    var log=Path.Combine(Environment.GetEnvironmentVariable("SMARTP_PLUGIN_DATA"),"rounds.txt");
    Console.WriteLine("READY\t1");
    for(string line;(line=Console.ReadLine())!=null;){
        if(line=="STOP")break;
        if(line.StartsWith("TURN\t")){File.AppendAllText(log,"turn\n");File.WriteAllText(log+".frame",line);}
        Console.WriteLine("OK");
    }return 0;
 }
}
