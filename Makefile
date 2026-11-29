CXX      = g++
CXXFLAGS = -std=c++23 -Wall -Wextra -O2
LDAP_SAMPLE = ldap-sample-main
LIBS 	 = -lldap -llber

all: twmailer-server twmailer-client

twmailer-server: twmailer-server.cpp common.h
	$(CXX) $(CXXFLAGS) -o $@ twmailer-server.cpp ldap_auth.cpp $(LIBS)

twmailer-client: twmailer-client.cpp $(LDAP_SAMPLE)/mypw.cpp common.h $(LDAP_SAMPLE)/mypw.h
	$(CXX) $(CXXFLAGS) -I$(LDAP_SAMPLE) -o $@ twmailer-client.cpp $(LDAP_SAMPLE)/mypw.cpp

clean:
	rm -f twmailer-server twmailer-client
