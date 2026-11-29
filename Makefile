CXX      = g++
CXXFLAGS = -std=c++23 -Wall -Wextra -O2
LIBS	 = -lldap -llber

all: twmailer-server twmailer-client

twmailer-server: twmailer-server.cpp ldap_auth.cpp common.h ldap_auth.h
	$(CXX) $(CXXFLAGS) -o $@ twmailer-server.cpp ldap_auth.cpp $(LIBS)

twmailer-client: twmailer-client.cpp mypw.cpp common.h mypw.h
	$(CXX) $(CXXFLAGS) -o $@ twmailer-client.cpp mypw.cpp

clean:
	rm -f twmailer-server twmailer-client
