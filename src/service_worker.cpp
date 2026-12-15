/*
Copyright (c) 2020, tevador <tevador@gmail.com>

All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are met:
	* Redistributions of source code must retain the above copyright
	  notice, this list of conditions and the following disclaimer.
	* Redistributions in binary form must reproduce the above copyright
	  notice, this list of conditions and the following disclaimer in the
	  documentation and/or other materials provided with the distribution.
	* Neither the name of the copyright holder nor the
	  names of its contributors may be used to endorse or promote products
	  derived from this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND
ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE
FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
*/

#include "service_worker.h"
#include "service.h"

namespace randomx {

	ServiceWorker::ServiceWorker(const Service& svc, unsigned id) :
		svc_(svc),
		id_(id)
	{
		vmSlot_[0] = vmSlot_[1] = -1;
		vmGeneration_[0] = vmGeneration_[1] = 0;
		// Both machines are created up front so that an allocation failure
		// stops the service at startup instead of failing the first request
		// that asks for the other variant.
		vms_[0] = nullptr;
		vms_[1] = nullptr;
		try {
			vms_[0] = svc.createMachine(0);
			vms_[1] = svc.createMachine(1);
		}
		catch (...) {
			svc.destroyMachine(vms_[0]);
			throw;
		}
	}

	ServiceWorker::~ServiceWorker() {
		svc_.destroyMachine(vms_[0]);
		svc_.destroyMachine(vms_[1]);
	}

}
