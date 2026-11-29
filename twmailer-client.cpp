#include <iostream>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>

#include "common.h"
#include "mypw.h"

#define  speak std::cout<<
#define error std::cerr <<
#define clear <<std::flush
#define blue "\033[1;34m"
#define green "\033[1;32m"
#define red "\033[1;31m"
#define resetc  "\033[0m"



bool askinput(const char* promt, std::string &out)
{
    speak promt clear;
    return static_cast<bool>(std::getline(std::cin, out)); //read stuff is written directly into out, return is true if the function read a line.
}

static void printmessages(LineReader &in)
{
    std::string line;
    in.readLine(line);
    speak blue << "Sender: " << resetc << line << "\n";
    in.readLine(line);
    speak blue << "Receiver: " << resetc << line << "\n";
    in.readLine(line);
    speak blue << "Subject: " << resetc << line << "\n";
    //this works because i know exactly what the first three lines of the server answer are going to be.
    while (in.readLine(line) && line != ".")
    {
        speak line << "\n";
    }
}
bool logincheck(bool loggedIn)
{
    if (!loggedIn)
    {
        speak red "You cannot do that without logging in!\n" resetc;
    }
    return loggedIn;
}
enum class Inboxstate {
    ConnectionError,
    Empty,
    NotEmpty,
};
static Inboxstate zeromessagecheck(const int fd, LineReader &in, std::string cmd)
{
    std::string line;
    if (!sendAll(fd, "LIST\n") || !in.readLine(line))
    {
        error red "Something went wrong. Check the server connection.\n" resetc;
        return Inboxstate::ConnectionError;
    }
    if (line == "ERR")
    {
        speak red "Not logged in\n" resetc;
        return Inboxstate::Empty;
    }
    int messagecount = std::atoi(line.c_str());
    for (int i = 0; i < messagecount && in.readLine(line); i++){}   //I have to read the lines even though i
    //dont do anything with them, otherwise the buffer stays filled with garbage
    if (messagecount == 0)
    {
        speak blue "No Messages to " + cmd + ". Ask your friends to send you some!\n" resetc;
        return Inboxstate::Empty;
    }
    return Inboxstate::NotEmpty;
}
int main(int argc, char* argv[])
{
    if (argc != 3)
    {
        speak red "This ain't how it works... Usage: " << argv[0] << " <ip> <port>\n" resetc;
        //argv[0] is always the program name, so this way we can change it later without rewrites.
        return 1;
    }
    int port = atoi(argv[2]); //returnes 0 for incompatible input, this will be filtered out in the range check later.
    sockaddr_in ipadress{}; //{} zero initializes the struct.
    ipadress.sin_family = AF_INET; //AF_INET has to be used for TCP/UDP connections.
    ipadress.sin_port = htons(static_cast<uint16_t>(port));
    //^htons converts from little endian to bit endian.
    //it then has to get cast to 16 bits which is the width of a TCP port-field,
    //otherwise the compiler would complain about "lost information" when narrowing to int.
    if (port< 1|| port > 65535 || inet_pton(AF_INET, argv[1], &ipadress.sin_addr) != 1)
    //inet_pton from arpa/inet.h parses the ip adress (xxx.xxx.xxx.xxx) with the dots
    //into the ip field in the sockaddr_in struct
    {
        error red "invalid ip or port. check your inputs and try again.\n" resetc;
        return 1;
    }
    int fd = socket(AF_INET, SOCK_STREAM, 0); //SOCK_STREAM is TCP, protocol 0 means take the default
    if (fd<0)   //socket return 0 on failure
    {
        perror("socket");
        return 1;
    }
    if (connect(fd, reinterpret_cast<sockaddr*>(&ipadress), sizeof(ipadress)) <0)
    //ip is an IPv4 specific struct, but for connect it has to be cast to a generic sockaddr*.
    {
        perror("connect");
        return 1;
    }
    LineReader in(fd); //this reads the server replies from the socket.
    speak green "Connected successfully.\n" resetc;

    std::string cmd;
    std::string field1;
    std::string field2;
    std::string field3;
    std::string line;
    std::string msg;
    bool loggedIn = false;
    speak red "Not logged in yet.\n" resetc;
    speak "Possible Commands until you log in: LOGIN, QUIT (q)\n";
    while (!loggedIn && askinput("", cmd))
    {
        if (cmd =="LOGIN")
        {
            if (!askinput("Username: ", field1))
            {
                break;
            }
            field2 = getpass();
            if (!sendAll(fd, "LOGIN\n" + field1 + "\n" + field2 + "\n")|| !in.readLine(line))
            {
                error red "Something went wrong, check the server connection.\n" resetc;
                break;
            }
            if (line=="OK")
            {
                loggedIn = true;
                speak green "Logged in as " << field1 << "\n" resetc;
            }else
            {
                loggedIn = false;
                speak red "Login failed. Maybe you forgot to turn on your VPN? Otherwise login information was incorrect.\n" resetc;
            }
            //TODO add response handeling for 1 minute lockout
        }else if (cmd == "QUIT" || cmd == "q")
        {
            speak green "Quitting...\n" resetc;
            sendAll(fd, "QUIT\n");
            break;
        }else if (cmd == "SEND" || cmd == "LIST" || cmd == "READ" || cmd == "DEL")
        {
            speak red "You have to be logged in for this action.\n" resetc;
        }else
        {
            speak red "Something went wrong. Maybe your command does not exist? Try again.\n" resetc;
        }
    }
    if (!loggedIn)
    {
        close(fd);
        return 0;
    }
    speak "Possible Commands: SEND, LIST, READ, DEL, QUIT (q)\n";
    while (askinput("", cmd))
    {
        if (cmd =="LOGIN" && loggedIn)
        {
            speak green "You are already logged in.\n" resetc;
        }
        else if (cmd == "SEND")
        {
            if (!logincheck(loggedIn)){continue;}
            if (!askinput("Reciever: ", field2) || !askinput("Subject (max. 80 chars): ", field3))
            {
                break;
            }
            msg = "SEND\n" + field2 + "\n" + field3 + "\n"; //looks kinda ugly but task pdf wants fields seperated by line.
            speak "Message (end with single line containing .\".\"): ";
            while (std::getline(std::cin, line))
            {
                msg+=line+"\n";
                if (line==".")
                {
                    break;
                }
            }
            if (!sendAll(fd, msg) || !in.readLine(line))
            //this sends the whole request and reads the server's reply. if it fails the connection failed.
            {
                error red "Something went wrong, check connection to server.\n" resetc;
                break;
            }if (line=="OK") //forgot this check earlier, intermediate printed message sent everytime.
            {
                speak green "Message sent." << "\n" resetc;
            }else
            {
                speak red "Sending failed...\n" resetc;
            }

        }else if (cmd =="LIST")
        {
            if (!logincheck(loggedIn)){continue;}
            if (!sendAll(fd, "LIST\n")|| !in.readLine(line))
            {
                error "Something went wrong, check connection to server.\n";
                break;
            }
            if (line=="ERR")
            {
                speak red "Not logged in\n" resetc;
                continue;
            }
            int n = std::atoi(line.c_str());
            if (n==0)
            {
                speak blue "No Messages to list. Ask your friends to send you some!\n" resetc;
                continue;
            }
            speak line << " messages\n";
            for (int i = 1; i<=n && in.readLine(line); i++)
            {
                speak i << ": " << line << "\n";
            }
        }else if (cmd =="READ")
        {
            if (!logincheck(loggedIn)){continue;}
            const Inboxstate state = zeromessagecheck(fd, in, "read");
            if (state == Inboxstate::ConnectionError){break;}
            if (state == Inboxstate::Empty){continue;}

            if (!askinput("Message id: ", field2))
            {
                break;
            }
            if (!sendAll(fd, "READ\n"+field2+"\n") || !in.readLine(line))
            {
                error red "Something went wrong, check connection to server.\n";
                break;
            }
            if (line=="OK")
            {
                printmessages(in);
            }else
            {
                speak red "Message does not exist.\n" resetc;
            }
        }else if (cmd =="DEL")
        {
            if (!logincheck(loggedIn)){continue;}
            const Inboxstate state = zeromessagecheck(fd, in, "delete");
            if (state == Inboxstate::ConnectionError){break;}
            if (state == Inboxstate::Empty){continue;}
            if (!askinput("Message id: ", field2))
            {
                break;
            }
            if (!sendAll(fd, "DEL\n" + field2 + "\n")|| !in.readLine(line))
            {
                error red "Something went wrong, check connection to server.\n" resetc;
                break;
            }
            if (line=="OK")
            {
                speak green "Message with id " red << field2 << green " was deleted.\n" resetc;
            }else
            {
                speak red "This message does not exist!\n" resetc;
            }
        }else if (cmd == "QUIT" || cmd == "q")
        {
            speak green "Quitting...\n" resetc;
            sendAll(fd, "QUIT\n");
            break;
        }else
        {
            speak red "Something went wrong. Maybe your command does not exist? Try again.\n" resetc;
        }
    }
    close(fd);
    return 0;


}